"""Read-only validation of the Windows distribution ZIP. Never extract or run its contents."""

import base64
import hashlib
import io
import json
import os
from pathlib import Path
import re
import stat
import struct
import subprocess
import sys
import zipfile

MAX_ZIP = 256 << 20
MAX_CONTENTS = 512 << 20
MAX_METADATA = 1 << 20
SUMS = "SHA256SUMS.txt"
INFO = "release-info.json"
MULTI = "multi-file/"
VERSION = re.compile(r"\d+\.\d+\.\d+(?:[-+][0-9A-Za-z.-]+)?", re.ASCII)
SHA = re.compile(r"[0-9a-f]{40}")


def check(condition, message):
    if not condition:
        raise ValueError(message)


def unique_object(pairs):
    obj = dict(pairs)
    check(len(obj) == len(pairs), "重复 JSON 字段")
    return obj


def validate_path(name):
    for part in name.split("/"):
        check(part and not part.endswith((" ", ".")) and not re.search(r'[<>:"\\|?*\x00-\x1f]', part)
              and not re.match(r"(?i)^(?:con|prn|aux|nul|com[1-9]|lpt[1-9])(?:\.|$)", part),
              "不安全或有歧义的 Windows 路径")


def inspect_package(blob, version, digest, verifier):
    check(VERSION.fullmatch(version), "无效的来源版本")
    check(0 < len(blob) <= MAX_ZIP, "压缩包大小超出限制")
    check("sha256:" + hashlib.sha256(blob).hexdigest() == digest, "归档与 GitHub 摘要不一致")
    hashes, manifests, seen, programs = {}, {}, set(), set()
    with zipfile.ZipFile(io.BytesIO(blob)) as archive:
        members = archive.infolist()
        check(len(members) <= 2048 and sum(m.file_size for m in members) <= MAX_CONTENTS,
              "归档文件数量或展开大小超出限制")
        for item in members:
            name = item.filename
            check(item.orig_filename == name and not item.flag_bits & 1, "非法名称或加密条目")
            validate_path(name.removesuffix("/") if item.is_dir() else name)
            key = name.rstrip("/").casefold()
            check(key not in seen, "归档路径重复")
            seen.add(key)
            mode = stat.S_IFMT(item.external_attr >> 16)
            check(mode in (0, stat.S_IFDIR if item.is_dir() else stat.S_IFREG), "不允许链接或特殊文件")
            if item.is_dir():
                check(item.file_size == 0, "目录条目包含数据")
                continue
            check(item.file_size > 0, "归档存在空文件")
            with archive.open(item) as stream:
                if name in (INFO, SUMS, MULTI + INFO, MULTI + SUMS):
                    check(item.file_size <= MAX_METADATA, "清单过大")
                    data = stream.read()
                    manifests[name] = data.decode("utf-8")
                    hashes[name] = hashlib.sha256(data).hexdigest()
                elif name in ("verify-release.mjs", MULTI + "verify-release.mjs"):
                    check(item.file_size <= MAX_METADATA, "校验脚本过大")
                    data = stream.read()
                    check(data.replace(b"\r\n", b"\n") == verifier.replace(b"\r\n", b"\n"),
                          "校验脚本与来源提交不一致")
                    hashes[name] = hashlib.sha256(data).hexdigest()
                else:
                    # Reject placeholders without loading any program or library.
                    if name.lower().endswith((".exe", ".com")):
                        header = stream.read(64)
                        check(len(header) == 64 and header[:2] == b"MZ", "程序文件无效")
                        offset = struct.unpack_from("<I", header, 60)[0]
                        check(64 <= offset <= item.file_size - 24, "程序文件头无效")
                        stream.seek(offset)
                        check(stream.read(4) == b"PE\0\0", "程序文件头无效")
                        programs.add(name)
                        stream.seek(0)
                    hashes[name] = hashlib.file_digest(stream, "sha256").hexdigest()

    file_keys = {name.casefold() for name in hashes}
    for name in hashes:
        parts = name.casefold().split("/")
        check(all("/".join(parts[:i]) not in file_keys for i in range(1, len(parts))),
              "归档路径同时是文件和目录")

    def validate_manifest(prefix):
        check(prefix + INFO in manifests and prefix + SUMS in manifests, "缺少完整发行清单")
        info = json.loads(manifests[prefix + INFO], object_pairs_hook=unique_object)
        check(isinstance(info, dict) and info.get("version") == version, "发行版本与来源提交不一致")
        check(info.get("host") == "windows" and info.get("nativeHost") is True
              and info.get("nodeHost") is False and info.get("verifier") == "verify-release.mjs",
              "发行类型错误")
        actual = {k[len(prefix):]: v for k, v in hashes.items() if k.startswith(prefix) and k != prefix + SUMS}
        recorded = {}
        for line in manifests[prefix + SUMS].splitlines():
            m = re.fullmatch(r"([a-fA-F0-9]{64}) \*(.+)", line)
            check(m and m[2] not in recorded, "校验和格式错误或条目重复")
            recorded[m[2]] = m[1].lower()
        check(recorded == actual, "校验清单有遗漏、多余条目或文件内容已改变")
        check(info.get("payloadFiles") == len(actual) - 1 and "verify-release.mjs" in actual,
              "载荷总数或校验文件不符")
        entries = info.get("entrypoints")
        check(isinstance(entries, dict) and all(prefix + path in programs for path in entries.values()),
              "清单引用了不存在的文件")
        return info

    root = validate_manifest("")
    multi = validate_manifest(MULTI)
    variants = root.get("variants")
    check(isinstance(variants, dict) and set(variants) == {"single-file", "multi-file"},
          "需要单文件和多文件两套发行目录")
    single = "single-file/chaoxing_plus.exe"
    check(root["entrypoints"].get("native") == single and
          variants["single-file"].get("executable") == single, "单文件入口不匹配")
    for name, field, path in (("nativeMulti", "native", "chaoxing_plus.exe"),
                              ("nativeConsole", "consoleHelper", "chaoxing_plus.com"),
                              ("nativePackage", "packageToSingle", "package-to-single/chaoxing_plus.exe")):
        key = "executable" if field == "native" else field
        check(root["entrypoints"].get(name) == MULTI + path and multi["entrypoints"].get(field) == path
              and variants["multi-file"].get(key) == MULTI + path, "内外两级入口不一致")
    return len(hashes)


def api(route, *, binary=False):
    # Only fixed GitHub API endpoints, never a URL from the manifest or an input.
    args = ["gh", "api", "repos/" + os.environ["GITHUB_REPOSITORY"] + "/" + route]
    if binary and route.startswith("releases/assets/"):
        args.extend(["-H", "Accept: application/octet-stream"])
    result = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=True, timeout=120)
    return result.stdout if binary else json.loads(result.stdout)


def select_source(event, payload, commit, artifact_id):
    check(SHA.fullmatch(commit), "无效的提交")
    if event == "workflow_dispatch":
        check(re.fullmatch(r"[1-9][0-9]{0,19}", artifact_id), "需要数字形式的本仓库产物 ID")
        item = api("actions/artifacts/" + artifact_id)
        origin = item["workflow_run"]
        check(item["id"] == int(artifact_id) and item["expired"] is False
              and item["name"] in ("Windows 发布包与校验和", "windows-release")
              and origin["head_branch"] == "main"
              and origin["head_repository_id"] == origin["repository_id"] == payload["repository"]["id"],
              "来源不是本仓库主线发行归档或归档已失效")
        sha = origin["head_sha"]
        route = "actions/artifacts/" + artifact_id + "/zip"
    else:
        check(event == "release" and payload["action"] == "published", "不支持的事件")
        choices = [a for a in payload["release"]["assets"] if a["name"].lower().endswith(".zip")
                   and "windows" in a["name"].lower() and a["state"] == "uploaded"]
        check(len(choices) == 1, "需要唯一一份文件名包含 windows 的发行 ZIP")
        item = choices[0]
        sha = commit
        route = "releases/assets/" + str(int(item["id"]))
    check(SHA.fullmatch(sha), "缺少来源提交")
    check(0 < item["size_in_bytes" if event == "workflow_dispatch" else "size"] <= MAX_ZIP, "无效的归档大小")
    check(re.fullmatch(r"sha256:[a-f0-9]{64}", item.get("digest") or ""), "缺少 GitHub 归档摘要")
    return sha, route, item["digest"]


def main():
    event = os.environ["GITHUB_EVENT_NAME"]
    commit = os.environ["GITHUB_SHA"]
    payload = json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_bytes())
    sha, route, digest = select_source(event, payload, commit, os.environ.get("ARTIFACT_ID", ""))
    source = api("contents/package.json?ref=" + sha)
    version = json.loads(base64.b64decode(source["content"]))["version"]
    check(VERSION.fullmatch(version), "来源版本格式错误")
    label = "发布附件" if event == "release" else ("同提交产物" if sha == commit else "历史产物复核")
    print(f"{label} · {version} · {sha}", flush=True)
    verifier = api("contents/windows/share-file/verify-release.mjs?ref=" + sha)
    files = inspect_package(api(route, binary=True), version, digest, base64.b64decode(verifier["content"]))
    with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as report:
        report.write(f"### Windows 归档完整性通过 · {label}\n\n"
                     f"来源提交 `{sha}` · 版本 `{version}` · {files} 个文件\n\n"
                     f"归档摘要 `{digest}`\n\n"
                     "仅对上述归档进行只读核验。未运行包内程序，不代表完整运行验收或批准发布。\n")
    print(f"Verified {files} files, both manifests and the archive digest.")


if __name__ == "__main__":
    try:
        main()
    except ValueError as err:
        print(str(err) if type(err) is ValueError else "发行元数据无法解析", file=sys.stderr)
        sys.exit(1)
    except (KeyError, TypeError, AttributeError, OSError, subprocess.SubprocessError,
            zipfile.BadZipFile, NotImplementedError):
        sys.exit("发行归档缺失、不可读取或结构无效")
