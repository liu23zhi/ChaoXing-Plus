#!/usr/bin/env python3
"""Unit and wire-protocol tests for the virtual CH552 usbredir USB HID emulator."""
import importlib.util
import json
from pathlib import Path
import socket
import struct
import tempfile
import threading
import time
import unittest
import urllib.request

HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("ch552_emu", HERE / "ch552-usbredir-emu.py")
emu_mod = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(emu_mod)


def make_v3_packet(op: int, seq: int = 1, obj: int = 0, count: int = 0,
                   pos: int = 0, tx: int = 0, payload: bytes = b"") -> bytes:
    pkt = bytearray(32)
    pkt[0:2] = b"TK"
    pkt[2] = emu_mod.PROTOCOL_V3
    pkt[3] = op
    struct.pack_into("<H", pkt, 4, seq)
    pkt[6] = obj
    pkt[7] = count
    struct.pack_into("<HH", pkt, 8, pos, tx)
    pkt[12:12 + len(payload)] = payload[:18]
    struct.pack_into("<H", pkt, 30, emu_mod.crc16_ccitt(bytes(pkt[:30])))
    return bytes(pkt)


def make_config_v2(cmd_ascii: bytes, fmt: int = 4, max_uses: int = 3) -> bytes:
    hdr = bytearray(16)
    hdr[0:4] = b"TKHW"
    hdr[4] = emu_mod.CFG_VERSION
    hdr[5] = emu_mod.CFG_ACTION_SCRIPT
    hdr[6] = fmt
    hdr[7] = 0
    struct.pack_into("<HH", hdr, 8, len(cmd_ascii), max_uses)
    crc = emu_mod.crc16_ccitt(bytes(hdr[:12]) + cmd_ascii)
    struct.pack_into("<HH", hdr, 12, crc, 0)
    return bytes(hdr) + cmd_ascii


def recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("unexpected EOF on usbredir socket")
        buf.extend(chunk)
    return bytes(buf)


def read_pkt(sock: socket.socket, use_64: bool) -> tuple[int, int, bytes]:
    hdr = recv_exact(sock, 16 if use_64 else 12)
    if use_64:
        ptype, length, pid = struct.unpack("<IIQ", hdr)
    else:
        ptype, length, pid = struct.unpack("<III", hdr)
    payload = recv_exact(sock, length) if length else b""
    return ptype, pid, payload


def send_pkt(sock: socket.socket, ptype: int, pid: int, payload: bytes, use_64: bool) -> None:
    if use_64:
        hdr = struct.pack("<IIQ", ptype, len(payload), pid)
    else:
        hdr = struct.pack("<III", ptype, len(payload), pid & 0xFFFFFFFF)
    sock.sendall(hdr + payload)


def decode_hid_reports_to_ascii(reports: list[bytes], caps_on: bool = False) -> str:
    """Decode CH552 Boot Keyboard 8-byte HID reports back to ASCII under US layout."""
    # Reverse map usage -> (unshifted, shifted)
    unshifted = {}
    shifted = {}
    for code in range(0x20, 0x7F):
        entry = emu_mod.ASCII_HID_MAP[code - 0x20]
        usage = entry & 0x7F
        if usage == 0:
            continue
        if entry & emu_mod.SHIFT_BIT:
            shifted[usage] = chr(code)
        else:
            unshifted[usage] = chr(code)

    out = []
    prev_usage = 0
    for rep in reports:
        mod = rep[0]
        usage = rep[2]
        if usage == 0 or usage == prev_usage:
            prev_usage = usage
            continue
        prev_usage = usage
        if usage == emu_mod.USAGE_CAPSLOCK:
            caps_on = not caps_on
            continue
        shift = bool(mod & emu_mod.KEY_MOD_LSHIFT)
        ch = shifted.get(usage) if shift else unshifted.get(usage)
        if ch is None:
            continue
        if caps_on and ch.isalpha():
            ch = ch.lower() if ch.isupper() else ch.upper()
        out.append(ch)
    return "".join(out)


class Ch552UsbRedirEmuTest(unittest.TestCase):
    def test_descriptors_and_protocol_v3_state(self):
        st = emu_mod.Ch552DeviceState(serial="1a2b3c4d")
        self.assertEqual(st.serial, "1A2B3C4D")

        # Device, config, serial, product, HID report descriptors, and STALL on 0xEE
        rc, dev = st.handle_control(0x80, 0x06, 0x0100, 0, 18, b"")
        self.assertEqual(rc, emu_mod.USB_REDIR_SUCCESS)
        self.assertEqual(dev, emu_mod.DEVICE_DESC)
        vid, pid, bcd = struct.unpack_from("<HHH", dev, 8)
        self.assertEqual((vid, pid, bcd), (0x1209, 0xC55D, 0x0300))

        rc, cfg = st.handle_control(0x80, 0x06, 0x0200, 0, 66, b"")
        self.assertEqual(rc, emu_mod.USB_REDIR_SUCCESS)
        self.assertEqual(len(cfg), 66)

        rc, ser = st.handle_control(0x80, 0x06, 0x0302, 0x0409, 255, b"")
        self.assertEqual(rc, emu_mod.USB_REDIR_SUCCESS)
        self.assertEqual(ser[2:].decode("utf-16-le"), "1A2B3C4D")

        rc, _ = st.handle_control(0x80, 0x06, 0x03EE, 0x0409, 255, b"")
        self.assertEqual(rc, emu_mod.USB_REDIR_STALL)

        rc, kbd_rd = st.handle_control(0x81, 0x06, 0x2200, 0, 127, b"")
        self.assertEqual((rc, kbd_rd), (emu_mod.USB_REDIR_SUCCESS, emu_mod.KBD_REPORT_DESC))

        rc, ven_rd = st.handle_control(0x81, 0x06, 0x2200, 1, 127, b"")
        self.assertEqual((rc, ven_rd), (emu_mod.USB_REDIR_SUCCESS, emu_mod.VENDOR_REPORT_DESC))

        # Protocol v3 OP_INFO & OP_READ(OBJ_IDENTITY)
        rep = st.handle_vendor_packet(make_v3_packet(emu_mod.OP_INFO, seq=1))
        self.assertEqual(rep[3], emu_mod.OP_INFO | 0x80)
        self.assertEqual(rep[6], emu_mod.ST_OK)
        self.assertEqual(rep[12:16].hex().upper(), "1A2B3C4D")
        self.assertEqual(rep[16], emu_mod.BOARD_CH552)
        self.assertEqual(struct.unpack_from("<H", rep, 30)[0], emu_mod.crc16_ccitt(rep[:30]))

        id_rep = st.handle_vendor_packet(
            make_v3_packet(emu_mod.OP_READ, seq=2, obj=emu_mod.OBJ_IDENTITY, count=16, pos=0, tx=50, payload=st.uid)
        )
        self.assertEqual(id_rep[6], emu_mod.ST_OK)
        self.assertEqual(id_rep[12:20].hex().upper(), "1122334455667788")
        self.assertEqual(id_rep[20:28].hex().upper(), "AABBCCDDEEFF0011")

        # Protocol v3 OBJ_CONFIG write + commit + readback
        blob = make_config_v2(b"echo CH552_OK", fmt=4, max_uses=5)
        cfg_crc = struct.unpack_from("<H", blob, 12)[0]
        begin_payload = st.uid + struct.pack("<H", cfg_crc)
        rep = st.handle_vendor_packet(
            make_v3_packet(emu_mod.OP_BEGIN, seq=2, obj=emu_mod.OBJ_CONFIG, count=5, pos=len(blob), tx=100, payload=begin_payload)
        )
        self.assertEqual(rep[6], emu_mod.ST_OK)
        for off in range(0, len(blob), 16):
            chunk = blob[off:off + 16]
            rep = st.handle_vendor_packet(
                make_v3_packet(emu_mod.OP_DATA, seq=3, obj=emu_mod.OBJ_CONFIG, count=len(chunk), pos=off, tx=100, payload=chunk)
            )
            self.assertEqual(rep[6], emu_mod.ST_OK)
        rep = st.handle_vendor_packet(
            make_v3_packet(emu_mod.OP_COMMIT, seq=4, obj=emu_mod.OBJ_CONFIG, count=0, pos=0, tx=100, payload=st.uid)
        )
        self.assertEqual(rep[6], emu_mod.ST_OK)

        readback = bytearray()
        for off in range(0, len(blob), 16):
            n = min(16, len(blob) - off)
            rep = st.handle_vendor_packet(
                make_v3_packet(emu_mod.OP_READ, seq=5, obj=emu_mod.OBJ_CONFIG, count=n, pos=off, tx=101, payload=st.uid)
            )
            self.assertEqual(rep[6], emu_mod.ST_OK)
            readback.extend(rep[12:12 + n])
        self.assertEqual(readback[0:14], blob[0:14])
        self.assertEqual(readback[14:16], b"\x5A\xA5")
        self.assertEqual(readback[16:], b"echo CH552_OK")

        # Protocol v3 OBJ_NAME updates USB product string descriptor dynamically
        new_name = "CX-CH552-Test".encode("utf-16-le")
        name_crc = emu_mod.crc16_ccitt(new_name)
        rep = st.handle_vendor_packet(
            make_v3_packet(emu_mod.OP_BEGIN, seq=6, obj=emu_mod.OBJ_NAME, count=5, pos=len(new_name), tx=200,
                           payload=st.uid + struct.pack("<H", name_crc))
        )
        self.assertEqual(rep[6], emu_mod.ST_OK)
        for off in range(0, len(new_name), 16):
            chunk = new_name[off:off + 16]
            rep = st.handle_vendor_packet(
                make_v3_packet(emu_mod.OP_DATA, seq=7, obj=emu_mod.OBJ_NAME, count=len(chunk), pos=off, tx=200, payload=chunk)
            )
            self.assertEqual(rep[6], emu_mod.ST_OK)
        rep = st.handle_vendor_packet(
            make_v3_packet(emu_mod.OP_COMMIT, seq=8, obj=emu_mod.OBJ_NAME, count=0, pos=0, tx=200, payload=st.uid)
        )
        self.assertEqual(rep[6], emu_mod.ST_OK)
        rc, prod = st.handle_control(0x80, 0x06, 0x0301, 0x0409, 255, b"")
        self.assertEqual(rc, emu_mod.USB_REDIR_SUCCESS)
        self.assertEqual(prod[2:].decode("utf-16-le"), "CX-CH552-Test")

    def test_usbredir_wire_and_control_api_roundtrip(self):
        with tempfile.TemporaryDirectory(prefix="ch552-emu-test-") as td:
            sock_path = str(Path(td) / "ch552.sock")
            emu = emu_mod.UsbRedirCh552Server(sock_path, serial="CAFE1234")
            httpd = emu_mod.make_control_server(emu, 0)
            ctrl_port = httpd.server_address[1]
            t_emu = threading.Thread(target=emu.serve_forever, daemon=True)
            t_http = threading.Thread(target=httpd.serve_forever, daemon=True)
            t_emu.start()
            t_http.start()

            def http_json(method: str, path: str, body=None) -> dict:
                req = urllib.request.Request(f"http://127.0.0.1:{ctrl_port}{path}", method=method)
                data = None
                if body is not None:
                    req.add_header("Content-Type", "application/json")
                    data = json.dumps(body).encode()
                with urllib.request.urlopen(req, data=data, timeout=5) as resp:
                    return json.loads(resp.read().decode())

            try:
                self.assertTrue(emu.ready.wait(timeout=5.0))
                cli = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                cli.settimeout(5.0)
                cli.connect(sock_path)
                try:
                    # 1. Exchange 12-byte hello -> switch to 64-bit ids
                    qemu_hello = b"qemu usb-redir guest 11.1.1".ljust(64, b"\x00") + struct.pack("<I", 0xFF)
                    send_pkt(cli, emu_mod.PKT_HELLO, 0, qemu_hello, use_64=False)
                    ptype, _pid, payload = read_pkt(cli, use_64=False)
                    self.assertEqual(ptype, emu_mod.PKT_HELLO)
                    peer_caps = struct.unpack_from("<I", payload, 64)[0]
                    self.assertTrue(peer_caps & (1 << emu_mod.CAP_BULK_STREAMS))
                    self.assertTrue(peer_caps & (1 << emu_mod.CAP_64BITS_IDS))

                    # Expect interface_info + ep_info + device_connect
                    t1, _, p1 = read_pkt(cli, use_64=True)
                    t2, _, p2 = read_pkt(cli, use_64=True)
                    t3, _, p3 = read_pkt(cli, use_64=True)
                    self.assertEqual((t1, t2, t3), (emu_mod.PKT_INTERFACE_INFO, emu_mod.PKT_EP_INFO, emu_mod.PKT_DEVICE_CONNECT))
                    self.assertEqual(len(p2), 32 * 3 + 32 * 2 + 32 * 4)  # with max_packet_size + max_streams
                    speed, _, _, _, vid, pid, bcd = struct.unpack("<BBBBHHH", p3)
                    self.assertEqual((speed, vid, pid, bcd), (emu_mod.USB_REDIR_SPEED_FULL, 0x1209, 0xC55D, 0x0300))

                    # 2. SET_CONFIGURATION(1) & start interrupt receiving on EP 0x81 & 0x82
                    send_pkt(cli, emu_mod.PKT_SET_CONFIGURATION, 10, struct.pack("<B", 1), use_64=True)
                    self.assertEqual(read_pkt(cli, use_64=True)[0], emu_mod.PKT_INTERFACE_INFO)
                    self.assertEqual(read_pkt(cli, use_64=True)[0], emu_mod.PKT_EP_INFO)
                    t_cfg, pid_cfg, p_cfg = read_pkt(cli, use_64=True)
                    self.assertEqual((t_cfg, pid_cfg, p_cfg), (emu_mod.PKT_CONFIGURATION_STATUS, 10, b"\x00\x01"))

                    for idx, ep in enumerate((0x81, 0x82), start=20):
                        send_pkt(cli, emu_mod.PKT_START_INTERRUPT_RECEIVING, idx, struct.pack("<B", ep), use_64=True)
                        t_ir, pid_ir, p_ir = read_pkt(cli, use_64=True)
                        self.assertEqual((t_ir, pid_ir, p_ir), (emu_mod.PKT_INTERRUPT_RECEIVING_STATUS, idx, bytes([0, ep])))

                    # 3. Vendor HID OP_INFO over Interrupt OUT 0x02 -> Interrupt IN 0x82
                    info_req = make_v3_packet(emu_mod.OP_INFO, seq=42)
                    send_pkt(cli, emu_mod.PKT_INTERRUPT_PACKET, 30, struct.pack("<BBH", 0x02, 0, 32) + info_req, use_64=True)
                    t_ack, pid_ack, p_ack = read_pkt(cli, use_64=True)
                    self.assertEqual((t_ack, pid_ack, p_ack), (emu_mod.PKT_INTERRUPT_PACKET, 30, struct.pack("<BBH", 0x02, 0, 0)))
                    t_rep, pid_rep, p_rep = read_pkt(cli, use_64=True)
                    self.assertEqual((t_rep, pid_rep), (emu_mod.PKT_INTERRUPT_PACKET, 0))
                    ep_r, st_r, len_r = struct.unpack_from("<BBH", p_rep, 0)
                    self.assertEqual((ep_r, st_r, len_r), (0x82, 0, 32))
                    self.assertEqual(p_rep[4 + 12:4 + 16].hex().upper(), "CAFE1234")

                    # 4. Keyboard typing via HTTP /type with simulated Windows CapsLock LED feedback
                    target_text = "Ch552_Hid-OK!CAFE1234"
                    kbd_reports = []
                    type_res = {}

                    def run_type():
                        type_res["out"] = http_json("POST", "/type", {
                            "text": target_text, "toggle_capslock": True, "key_delay_ms": 5,
                        })

                    t_type = threading.Thread(target=run_type, daemon=True)
                    t_type.start()
                    caps_led = 0
                    while t_type.is_alive() or not type_res:
                        cli.settimeout(0.2)
                        try:
                            pt, _pid, pl = read_pkt(cli, use_64=True)
                        except socket.timeout:
                            continue
                        if pt == emu_mod.PKT_INTERRUPT_PACKET:
                            ep_k, _st, ln = struct.unpack_from("<BBH", pl, 0)
                            if ep_k == 0x81 and ln == 8:
                                rep = pl[4:12]
                                kbd_reports.append(rep)
                                # Simulate Windows kbdhid.sys toggling CapsLock LED when USAGE_CAPSLOCK is pressed
                                if rep[2] == emu_mod.USAGE_CAPSLOCK:
                                    caps_led ^= emu_mod.LED_CAPS_LOCK
                                    ctrl_hdr = struct.pack("<BBBBHHH", 0x00, 0x09, 0x21, 0, 0x0200, 0, 1)
                                    send_pkt(cli, emu_mod.PKT_CONTROL_PACKET, 99, ctrl_hdr + bytes([caps_led]), use_64=True)
                        elif pt == emu_mod.PKT_CONTROL_PACKET:
                            pass
                    t_type.join(timeout=5.0)
                    self.assertTrue(type_res["out"]["ok"])
                    self.assertTrue(type_res["out"]["led_saw_on"])
                    self.assertTrue(type_res["out"]["led_saw_restore"])
                    decoded = decode_hid_reports_to_ascii(kbd_reports, caps_on=False)
                    self.assertEqual(decoded, target_text)

                    # 5. Hot-unplug via /disconnect
                    disc_holder = {}
                    t_disc = threading.Thread(target=lambda: disc_holder.setdefault("r", http_json("POST", "/disconnect")), daemon=True)
                    t_disc.start()
                    cli.settimeout(2.0)
                    while True:
                        pt, _pid, _pl = read_pkt(cli, use_64=True)
                        if pt == emu_mod.PKT_DEVICE_DISCONNECT:
                            send_pkt(cli, emu_mod.PKT_DEVICE_DISCONNECT_ACK, 0, b"", use_64=True)
                            break
                    t_disc.join(timeout=3.0)
                    self.assertFalse(disc_holder["r"]["attached"])

                    status = http_json("GET", "/status")
                    self.assertFalse(status["attached"])
                    self.assertEqual(status["serial"], "CAFE1234")
                    self.assertEqual(status["vendor_rx_count"], 1)
                    self.assertEqual(status["kbd_led_events"], [2, 0])
                finally:
                    cli.close()
            finally:
                emu.stop()
                httpd.shutdown()
                httpd.server_close()
                t_emu.join(timeout=3.0)


if __name__ == "__main__":
    unittest.main()
