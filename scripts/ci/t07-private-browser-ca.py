#!/usr/bin/env python3
"""Import one public CA for the T07 Linux browser fixture, never a real HOME."""

import base64
from contextlib import contextmanager
import ctypes as C
import os
from pathlib import Path
import re
import stat
import sys


DIR_FLAGS = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC
PEM_LIMIT = 32 * 1024
NICKNAME = b"T07 fixture-only server CA"


def absolute_path(value):
    path = Path(value)
    if path.anchor != "/" or value != os.path.normpath(value):
        raise ValueError("expected a canonical absolute fixture path")
    return path


@contextmanager
def open_directory(path):
    fd = os.open("/", DIR_FLAGS)
    try:
        for part in path.parts[1:]:
            child = os.open(part, DIR_FLAGS, dir_fd=fd)
            os.close(fd)
            fd = child
        yield fd
    finally:
        os.close(fd)


def require_owned_directory(fd):
    info = os.fstat(fd)
    if info.st_uid != os.getuid() or stat.S_IMODE(info.st_mode) != 0o700:
        raise ValueError("fixture directory must be owned by this user and mode 0700")


def read_public_ca(path):
    with open_directory(path.parent) as directory:
        require_owned_directory(directory)
        fd = os.open(path.name, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK, dir_fd=directory)
        with os.fdopen(fd, "rb") as source:
            info = os.fstat(source.fileno())
            if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or info.st_uid != os.getuid() or info.st_mode & 0o022:
                raise ValueError("expected an owned regular public CA file")
            pem = source.read(PEM_LIMIT + 1)
    if len(pem) > PEM_LIMIT:
        raise ValueError("public CA exceeds fixture limit")
    match = re.fullmatch(rb"-----BEGIN CERTIFICATE-----\r?\n([A-Za-z0-9+/=\r\n]+)"
                         rb"\r?\n-----END CERTIFICATE-----(?:\r?\n)?", pem)
    if not match:
        raise ValueError("expected exactly one public PEM certificate")
    der = base64.b64decode(b"".join(match.group(1).splitlines()), validate=True)
    if len(der) < 3 or der[0] != 0x30:
        raise ValueError("invalid certificate DER")
    if der[1] < 128:
        head, size = 2, der[1]
    else:
        width = der[1] & 127
        if not 1 <= width <= 3 or len(der) <= 2 + width or der[2] == 0:
            raise ValueError("invalid certificate DER length")
        head = 2 + width
        size = int.from_bytes(der[2:head], "big")
        if size < 128:
            raise ValueError("non-canonical certificate DER length")
    if head + size != len(der):
        raise ValueError("certificate DER has trailing or missing bytes")
    return der


class Item(C.Structure):
    _fields_ = [("type", C.c_int), ("data", C.POINTER(C.c_ubyte)), ("len", C.c_uint)]


class Trust(C.Structure):
    _fields_ = [("ssl", C.c_uint), ("email", C.c_uint), ("object_signing", C.c_uint)]


def api(lib, name, result, *args):
    fn = getattr(lib, name)
    fn.restype, fn.argtypes = result, list(args)
    return fn


def import_ca(home, home_fd, der):
    nss, nspr = C.CDLL("libnss3.so"), C.CDLL("libnspr4.so")
    ptr, num, text = C.c_void_p, C.c_int, C.c_char_p
    error = api(nspr, "PR_GetError", num)
    handle = api(nss, "CERT_GetDefaultCertDB", ptr)
    cert_new = api(nss, "CERT_NewTempCertificate", ptr, ptr, C.POINTER(Item), text, num, num)
    cert_free = api(nss, "CERT_DestroyCertificate", None, ptr)
    shutdown = api(nss, "NSS_Shutdown", num)

    def checked(value, label):
        if value != 0:
            raise RuntimeError(f"{label} failed (NSS {error()})")

    def present(value, label):
        if not value:
            raise RuntimeError(f"{label} failed (NSS {error()})")
        return value

    raw = (C.c_ubyte * len(der)).from_buffer_copy(der)
    item = Item(0, raw, len(der))
    checked(api(nss, "NSS_NoDB_Init", num, text)(None), "validate CA without a DB")
    cert = None
    try:
        cert = present(cert_new(handle(), item, None, 0, 1), "parse CA")
        if not api(nss, "CERT_IsCACert", num, ptr, C.POINTER(C.c_uint))(cert, None):
            raise ValueError("fixture certificate is not a CA")
    finally:
        if cert:
            cert_free(cert)
        checked(shutdown(), "finish CA validation")

    # mkdir is exclusive, and openat with O_NOFOLLOW refuses redirected paths.
    # Chromium uses the legacy per-HOME NSS path when it already exists.
    os.mkdir(".pki", 0o700, dir_fd=home_fd)
    pki_fd = os.open(".pki", DIR_FLAGS, dir_fd=home_fd)
    try:
        os.mkdir("nssdb", 0o700, dir_fd=pki_fd)
    finally:
        os.close(pki_fd)
    init = api(nss, "NSS_InitReadWrite", num, text)
    slot_get = api(nss, "PK11_GetInternalKeySlot", ptr)
    slot_free = api(nss, "PK11_FreeSlot", None, ptr)
    slot_needs_init = api(nss, "PK11_NeedUserInit", num, ptr)
    slot_init = api(nss, "PK11_InitPin", num, ptr, text, text)
    slot_import = api(nss, "PK11_ImportCert", num, ptr, ptr, C.c_ulong, text, num)
    decode = api(nss, "CERT_DecodeTrustString", num, C.POINTER(Trust), text)
    change = api(nss, "CERT_ChangeCertTrust", num, ptr, ptr, C.POINTER(Trust))
    sql_dir = os.fsencode("sql:" + str(home / ".pki" / "nssdb"))
    expected = Trust()
    checked(init(sql_dir), "initialize private DB")
    cert = slot = None
    try:
        default_db = present(handle(), "default private DB")
        slot = present(slot_get(), "private slot")
        if slot_needs_init(slot):
            checked(slot_init(slot, None, None), "initialize empty slot")
        cert = present(cert_new(default_db, item, NICKNAME, 0, 1), "load public CA")
        checked(slot_import(slot, cert, 0, NICKNAME, 0), "import public CA")
        checked(decode(expected, b"C,,"), "scope to TLS server trust")
        checked(change(default_db, cert, expected), "store private trust")
    finally:
        if cert:
            cert_free(cert)
        if slot:
            slot_free(slot)
        checked(shutdown(), "close private DB")

    checked(init(sql_dir), "reopen private DB")
    cert = None
    try:
        observed = Trust()
        find = api(nss, "CERT_FindCertByNickname", ptr, ptr, text)
        get_trust = api(nss, "CERT_GetCertTrust", num, ptr, C.POINTER(Trust))
        cert = present(find(handle(), NICKNAME), "find the persisted public CA")
        checked(get_trust(cert, observed), "read the persisted trust")
        if bytes(observed) != bytes(expected):
            raise RuntimeError("unmatched persisted TLS trust")
    finally:
        if cert:
            cert_free(cert)
        checked(shutdown(), "close reopened private DB")


def main(owned_home, ca_file):
    home = absolute_path(owned_home)
    root = home.parent
    if (os.environ.get("HOME") != owned_home or home.name != "home"
            or not re.fullmatch(r"t07-browser-[A-Za-z0-9]{6}", root.name)):
        raise ValueError("expected HOME in a private t07-browser-* fixture scratch directory")
    if root.parent not in (Path("/tmp"), Path("/var/tmp")):
        # The Linux suite owns an outer directory so that the parent can
        # dispose of the profile even if the provider terminates the driver.
        if (root.parent.parent not in (Path("/tmp"), Path("/dev/shm"))
                or not re.fullmatch(r"t08-browser\.[A-Za-z0-9]{8}", root.parent.name)):
            raise ValueError("unexpected fixture directory")
        with open_directory(root.parent) as parent_fd:
            require_owned_directory(parent_fd)
    os.umask(0o077)
    with open_directory(root) as root_fd:
        require_owned_directory(root_fd)
        home_fd = os.open("home", DIR_FLAGS, dir_fd=root_fd)
        try:
            require_owned_directory(home_fd)
            import_ca(home, home_fd, read_public_ca(absolute_path(ca_file)))
        finally:
            os.close(home_fd)
    print("NSS_PRIVATE_DB_READY trust=C,,")


if __name__ == "__main__":
    try:
        if len(sys.argv) != 3:
            raise ValueError("usage: t07-private-browser-ca.py OWNED_HOME CA_PEM")
        main(*sys.argv[1:])
    except (OSError, ValueError, RuntimeError) as exc:
        print(f"T07 private NSS import refused: {exc}", file=sys.stderr)
        sys.exit(1)
