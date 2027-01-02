#!/usr/bin/env python3
"""Check the shape of the unified single-file joint Linux/Windows CI, release, real-client and destruct gates."""
from collections import Counter
import json
import subprocess
from pathlib import Path
import re
import sys

import yaml

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
MANIFEST = HERE / "test-manifest.json"
WIN = "./scripts/ci/"
RUN_SUITE = "node scripts/ci/run-suite.mjs "
BUILD = ("npm ci", "npm run build")
WEB_ASSETS = (*BUILD, "npm run build:windows")
PREP_WIN = WIN + "prepare-windows-test-environment.ps1 -RequireBrowsers"

ALLOWED_ACTION_RE = re.compile(
    r"actions/(?:checkout|setup-node|setup-go|upload-artifact|download-artifact|cache/restore|cache/save)@[0-9a-f]{40}"
)
DISALLOWED_JOB_ENV_CONTEXT_RE = re.compile(r"\$\{\{[^}]*\b(?:runner|steps|job)\.", re.IGNORECASE)
CHINESE_RE = re.compile(r"[\u3400-\u9fff]")

SHARED_BUILD_ARTIFACT = "Windows 原生测试可执行文件-${{ github.sha }}"
SAME_REPO_EXPR = "github.event_name != 'pull_request' || github.event.pull_request.head.repo.full_name == github.repository"

LINUX_RUN = {
    "source-checks": (
        *BUILD,
        "python3 -B scripts/ci/release-archive.test.py",
        "python3 -B scripts/ci/ch552-usbredir-emu.test.py",
        "bash scripts/ci/qemu-win-guest-scripts.test.sh",
        "node scripts/ci/owned-unit.mjs",
        'node scripts/ci/check-coverage.mjs "$RUNNER_TEMP/cx-ci/source.tap"',
        "/usr/bin/python3 -B scripts/ci/check-joint-workflow.py .github/workflows/ci.yml",
        "/usr/bin/python3 -B scripts/ci/check-joint-workflow.test.py",
    ),
    "service-contract": ("npm ci", RUN_SUITE + "legacy-service", RUN_SUITE + "current-service"),
    "linux-browser": (*BUILD, "go mod download", "bash scripts/ci/t08-ordinary-browser-linux.sh --all"),
    "kvm-probe": (),
    "qemu-destruct-linux-guest": (
        "bash scripts/ci/qemu-guest-destruct-linux.test.sh",
        "bash scripts/ci/qemu-guest-destruct-linux.sh --phase prepare",
        "bash scripts/ci/qemu-guest-destruct-linux.sh --phase boot",
        "bash scripts/ci/qemu-guest-destruct-linux.sh --phase register",
        "bash scripts/ci/qemu-guest-destruct-linux.sh --phase powercut",
        "bash scripts/ci/qemu-guest-destruct-linux.sh --phase replay",
        "bash scripts/ci/qemu-guest-destruct-linux.sh --phase reboot2",
        "bash scripts/ci/qemu-guest-destruct-linux.sh --phase replay2",
        "bash scripts/ci/qemu-guest-destruct-linux.sh --phase teardown",
    ),
    "build-guest-image": (
        "bash scripts/ci/qemu-win-guest-image.sh --phase check-cache",
        "bash scripts/ci/qemu-win-guest-image.sh --phase gen-keys",
        "bash scripts/ci/qemu-win-guest-image.sh --phase place-and-verify",
        "bash scripts/ci/qemu-win-guest-image.sh --phase stage-cache",
    ),
    "qemu-shutdown-destruct": (
        "bash scripts/ci/qemu-win-guest-destruct.sh --phase check-cache",
        "bash scripts/ci/qemu-win-guest-destruct.sh --phase kvm-qemu",
        "bash scripts/ci/qemu-win-guest-destruct.sh --phase check-wiring",
        "bash scripts/ci/qemu-win-guest-destruct.sh --phase boot",
        "bash scripts/ci/qemu-win-guest-destruct.sh --phase deploy",
        "bash scripts/ci/qemu-win-guest-destruct.sh --phase register",
        "bash scripts/ci/qemu-win-guest-destruct.sh --phase reboot",
        "bash scripts/ci/qemu-win-guest-destruct.sh --phase replay",
        "bash scripts/ci/qemu-win-guest-destruct.sh --phase teardown",
    ),
    "qemu-ch552-win-guest": (
        "bash scripts/ci/qemu-win-guest-ch552.sh --phase check-cache",
        "bash scripts/ci/qemu-win-guest-ch552.sh --phase kvm-qemu",
        "bash scripts/ci/qemu-win-guest-ch552.sh --phase check-wiring",
        "bash scripts/ci/qemu-win-guest-ch552.sh --phase boot",
        "bash scripts/ci/qemu-win-guest-ch552.sh --phase deploy",
        "bash scripts/ci/qemu-win-guest-ch552.sh --phase verify-sn",
        "bash scripts/ci/qemu-win-guest-ch552.sh --phase verify-vendor-hid",
        "bash scripts/ci/qemu-win-guest-ch552.sh --phase verify-keyboard-hid",
        "bash scripts/ci/qemu-win-guest-ch552.sh --phase verify-unplug-persist",
        "bash scripts/ci/qemu-win-guest-ch552.sh --phase teardown",
    ),
}

WINDOWS_RUN = {
    "windows-build": (*BUILD, "npm run build:windows -- --release", "npm run build:native"),
    "windows-browser": (*BUILD, RUN_SUITE + "extension"),
    "windows-panels": (*WEB_ASSETS, RUN_SUITE + "panels"),
    "windows-content": (*WEB_ASSETS, RUN_SUITE + "content"),
    "windows-native": (
        *BUILD,
        WIN + "owned-native-contracts.ps1",
        WIN + "owned-native-contracts.ps1 -IsolatedLauncherDiagnosticOnly",
        WIN + "ordinary-win-agreement.ps1 -TiKuHelperRoot ./.t04-owned-provider",
        WIN + "tiku-launcher-native-contract.ps1 -TiKuHelperRoot ./.joint-service",
    ),
    "windows-modules": (
        "npm ci",
        "npm run build:windows",
        WIN + "owned-windows-modules.ps1",
        RUN_SUITE + "modules",
        RUN_SUITE + "artifact",
    ),
    "windows-offline": (WIN + "t06-offline/run.ps1",),
    "windows-package": ("npm ci", RUN_SUITE + "package", WIN + "windows-build-entry.test.ps1"),
    "windows-full-host": (
        "npm ci",
        PREP_WIN,
        RUN_SUITE + "full-host",
        RUN_SUITE + "real-client-unit",
        RUN_SUITE + "desktop-env",
    ),
    "windows-full-browser": ("npm ci", PREP_WIN, RUN_SUITE + "full-host-browser"),
    "windows-full-window": ("npm ci", PREP_WIN, RUN_SUITE + "full-window"),
    "windows-destructive": ("npm ci", PREP_WIN, RUN_SUITE + "destructive"),
    "windows-wiring-probe": (
        "./scripts/vm/run-shutdown-destruct.ps1 -Stage shutdown -NoShutdown",
        "./scripts/vm/run-shutdown-destruct.ps1 -Stage resume -ReplayRunOnce",
    ),
    "windows-release": (
        "npm ci",
        PREP_WIN,
        RUN_SUITE + "full-product",
        "npm run release:windows",
        WIN + "verify-windows-release.ps1",
    ),
    "windows-real-client-discovery": (),
    "windows-real-client": (),
}
for profile in ("legacy", "current"):
    WINDOWS_RUN["windows-device-" + profile] = (
        WIN + "d04-winhttp/test-hosted-cleanup.ps1",
        WIN + "d04-winhttp/test-hosted.ps1 -ProviderProfile " + profile,
    )

REQUIRED_RUN = {**LINUX_RUN, **WINDOWS_RUN}
WINDOWS_JOBS = set(WINDOWS_RUN)
WINDOWS_BUILD_CONSUMERS = {
    "windows-full-host",
    "windows-full-browser",
    "windows-full-window",
    "windows-destructive",
    "windows-wiring-probe",
    "windows-release",
}
REAL_CLIENT_JOBS = {"windows-real-client-discovery", "windows-real-client"}

NEEDS = set(REQUIRED_RUN)
STACK = NEEDS | {"joint-gate"}
LINUX_TAP_JOBS = {"source-checks", "service-contract", "linux-browser"}
WINDOWS_TAP_JOBS = {
    "windows-browser",
    "windows-panels",
    "windows-content",
    "windows-native",
    "windows-modules",
    "windows-package",
    "windows-full-host",
    "windows-full-browser",
    "windows-full-window",
    "windows-destructive",
    "windows-release",
}
TAP_JOBS = LINUX_TAP_JOBS | WINDOWS_TAP_JOBS
DRIVER_GROUPS = {"workflow", "contracts", "device", "modules", "package", "full-host", "full-product", "destructive"}

PROVIDER_SECRET = "TIKUHELPER_READONLY_DEPLOY_KEY"
PROVIDER_KEY = "${{ secrets." + PROVIDER_SECRET + " }}"
PROVIDER_CHECKOUT = "actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1"
CURRENT = "a04db1d49b72ecc1c8c53ffe8162c28a99fd395c"
PROVIDERS = {
    "service-contract": {".joint-service": "56acb76dc6a92b875abf26781bfab44e787a3880", ".current-service": CURRENT},
    # This isolated Gin fixture also observes the segmented extension run-log route.
    "linux-browser": {".current-service": "1b7076d44d0fe96d30ffb187ae430f5e66dd574e"},
    "windows-native": {
        ".joint-service": "724b497a03ad6b8d27377cd437e440007de70341",
        ".t04-owned-provider": "323227b75fa8ae2151a5f0cb361d1006a6c1aa2a",
    },
    "windows-device-legacy": {".d04-owned-provider": "82a8017e48d9051a13f878691bd188b70ab254d8"},
    "windows-device-current": {".d04-owned-provider": CURRENT},
}
SUMMARY_MARKERS = (
    "浏览器扩展发行 ZIP",
    "Windows 完整产品构建、自检与归档核验",
    "真实第三方客户端注入",
    "破坏性清理与真重启关机自毁",
    "Windows 客机 CH552 唯一 ID 采集与双接口 HID 验证",
    "Windows 物理真机与生产上线验收",
)
LEGACY_ATTACH_EXCLUDED_MJS = {
    "scripts/windows-native-attach.test.mjs",
    "scripts/windows-native-audit.browser.mjs",
    "scripts/windows-native-config.browser.mjs",
    "scripts/windows-native-diagnostics.test.mjs",
    "scripts/windows-native-endpoint-probe.test.mjs",
    "scripts/windows-native-lifecycle.browser.mjs",
    "scripts/windows-native-lifecycle.test.mjs",
    "scripts/windows-native-transport.test.mjs",
}


def candidates():
    # Discovery is deliberately read-only. Never run files just because they match a glob.
    paths = subprocess.check_output(
        ["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard"], cwd=ROOT
    ).decode().split("\0")
    return {
        p
        for p in paths
        if (
            re.fullmatch(
                r"scripts/(?:.*/)?(?:[^/]+\.(?:test|spec|browser)\.(?:[cm]?[jt]sx?|py|ps1|sh)|[^/]+_test\.go|test-[^/]+\.ps1)",
                p,
            )
            or re.fullmatch(r"windows/.*/tests/[^/]+\.c", p)
        )
    }


def inventory_errors(plan, available):
    errors = []
    suites, drivers, jobs = (plan[name] for name in ("suites", "drivers", "jobs"))
    if set(jobs) != TAP_JOBS or set(drivers) != DRIVER_GROUPS:
        errors.append("inventory job or driver group is missing or unknown")
    scheduled = [key for keys in jobs.values() for key in keys]
    if sorted(scheduled) != sorted(suites) or not all(jobs.values()):
        errors.append("every suite must be assigned to exactly one job")

    mandatory_suite_files = (
        ("source", "scripts/ci/extension-release.test.mjs"),
        ("full-product", "scripts/windows-native-self-check.test.mjs"),
        ("full-product", "scripts/windows-native-package-launcher.test.mjs"),
        ("destructive", "scripts/windows-native-purge.test.mjs"),
        ("destructive", "scripts/windows-native-wipe.test.mjs"),
        ("destructive", "scripts/windows-native-multi-restrictions.test.mjs"),
        ("real-client-unit", "scripts/inject-report-verdict.test.mjs"),
        ("real-client-unit", "scripts/windows-real-client-cleanup.test.mjs"),
    )
    for suite_name, path in mandatory_suite_files:
        if path not in suites.get(suite_name, []):
            errors.append(f"mandatory test missing from {suite_name}: {path}")
    mandatory_drivers = (
        ("workflow", "scripts/ci/release-archive.test.py"),
        ("workflow", "scripts/ci/ch552-usbredir-emu.test.py"),
        ("workflow", "scripts/ci/qemu-win-guest-scripts.test.sh"),
        ("destructive", "scripts/ci/qemu-guest-destruct-linux.test.sh"),
        ("destructive", "windows/native-source/tests/purge-tests.c"),
        ("destructive", "windows/native-source/tests/ch552-hid-probe.c"),
        ("full-host", "windows/hook-source/tests/proxy-test.c"),
    )
    for group_name, path in mandatory_drivers:
        if path not in drivers.get(group_name, []):
            errors.append(f"mandatory driver missing from {group_name}: {path}")

    all_files = []
    for name, paths in suites.items():
        if not paths or not all(p.endswith((".test.mjs", ".browser.mjs")) for p in paths):
            errors.append(f"{name}: invalid or empty Node suite")
        all_files.extend(paths)
    for name, paths in drivers.items():
        if not paths or any(p.endswith(".mjs") for p in paths):
            errors.append(f"{name}: invalid or empty driver group")
        all_files.extend(paths)
    for entry in plan["excluded"]:
        if not entry["reason"].strip() or not entry["files"]:
            errors.append("every non-hosted group needs files and a reason")
        disallowed_mjs = [p for p in entry["files"] if p.endswith(".mjs") and p not in LEGACY_ATTACH_EXCLUDED_MJS]
        if disallowed_mjs:
            errors.append("Node test files outside legacy --attach allowlist must not be excluded: " + ", ".join(disallowed_mjs))
        all_files.extend(entry["files"])
    for label, paths in (
        ("unassigned", available - set(all_files)),
        ("missing", set(all_files) - available),
        ("duplicate", {p for p, n in Counter(all_files).items() if n > 1}),
    ):
        if paths:
            errors.append(f"{label} tests: " + ", ".join(sorted(paths)))
    return errors


def check_commands(require, name, job, commands):
    lines = [line.strip() for step in job.get("steps", []) for line in str(step.get("run", "")).splitlines()]
    if name in TAP_JOBS:
        commands = (*commands, RUN_SUITE + "--verify " + name)
    for command in commands:
        require(lines.count(command) == 1, f"{name}: expected one direct invocation of {command}")
    if name in TAP_JOBS and RUN_SUITE + "--verify " + name in lines:
        require(lines[-1] == RUN_SUITE + "--verify " + name, f"{name}: verify results after every test")


def check_step_actions(require, job_id, job, *, allow_lfs=False, allow_prep_soft_fail=False):
    require(bool(CHINESE_RE.search(str(job.get("name", "")))), f"{job_id}: job must have a Chinese display name")
    providers = {}
    tap_uploads = 0
    release_uploads = 0
    shared_build_downloads = 0
    for idx, step in enumerate(job.get("steps", []), 1):
        require(
            bool(CHINESE_RE.search(str(step.get("name", "")))),
            f"{job_id}#{idx}: every step must have a Chinese display name",
        )
        action = step.get("uses", "")
        step_run = str(step.get("run", ""))
        is_prep_soft = allow_prep_soft_fail and "prepare-windows-real-client-environment.ps1" in step_run
        if not is_prep_soft:
            require("continue-on-error" not in step, f"{job_id}: no soft failure")
        require(not action or bool(ALLOWED_ACTION_RE.fullmatch(action)), f"{job_id}: only pinned official actions ({action})")
        opts = step.get("with", {}) or {}
        if action.startswith("actions/download-artifact@"):
            if opts.get("name") == SHARED_BUILD_ARTIFACT:
                shared_build_downloads += 1
        if action.startswith("actions/upload-artifact@"):
            name = opts.get("name", "")
            raw_days = str(opts.get("retention-days", "")).strip()
            days = int(raw_days) if raw_days.isdigit() else 0
            require(str(opts.get("compression-level", "")).strip() != "0", f"{job_id}/{name}: avoid uncompressed artifact uploads")
            if name == job_id + "-report":
                tap_uploads += 1
                paths = ["${{ runner.temp }}/cx-ci/*.tap"]
                if job_id == "windows-modules":
                    paths.append("${{ runner.temp }}/cx-ci/build.json")
                require(
                    job_id in TAP_JOBS
                    and opts.get("path", "").splitlines() == paths
                    and opts.get("if-no-files-found") == "error",
                    f"{job_id}: upload only file-level TAP reports and approved build metadata",
                )
                require(step.get("if") == "${{ !cancelled() }}", f"{job_id}: keep TAP even after a failed test")
                require(1 <= days <= 2, f"{job_id}: TAP retention-days must stay within 1..2 days")
            elif job_id == "windows-release" and name == "Windows 发布包与校验和":
                release_uploads += 1
                require(
                    opts.get("path", "").strip() == "windows/native-build/release/"
                    and opts.get("if-no-files-found") == "error",
                    "windows-release: release artifact must upload windows/native-build/release/",
                )
                require(1 <= days <= 7, "windows-release: release artifact retention-days must stay within 1..7 days")
            else:
                require(1 <= days <= 2, f"{job_id}/{name}: intermediate artifact retention-days must stay within 1..2 days")
                if job_id == "windows-build" and name.startswith("Windows 原生测试可执行文件-"):
                    uploaded_paths = [line.strip() for line in opts.get("path", "").splitlines() if line.strip()]
                    require(
                        "windows/native-build/" not in uploaded_paths
                        and "windows/native-build/bin/" in uploaded_paths,
                        "windows-build: exclude intermediate build/release directories from shared build artifact",
                    )
        if action.startswith("actions/checkout@"):
            forbidden_opts = {"submodules", "token"}
            if "repository" not in opts:
                forbidden_opts.add("ssh-key")
            if not allow_lfs:
                forbidden_opts.add("lfs")
            require(
                opts.get("persist-credentials") == "false" and not (forbidden_opts & set(opts)),
                f"{job_id}: checkout must not persist credentials or unexpected options",
            )
            if allow_lfs:
                require(opts.get("lfs") == "true", f"{job_id}: real-client job must enable Git LFS checkout")
            if "repository" in opts:
                path = opts.get("path")
                pinned = PROVIDERS.get(job_id, {})
                require(
                    path in pinned and path not in providers
                    and action == PROVIDER_CHECKOUT
                    and set(step) == {"name", "uses", "with"}
                    and opts == {
                        "repository": "liu23zhi/TiKuHelper",
                        "path": path,
                        "ref": pinned[path],
                        "ssh-key": PROVIDER_KEY,
                        "ssh-strict": "true",
                        "persist-credentials": "false",
                    },
                    f"{job_id}: expected a pinned, read-only TiKuHelper checkout with strict SSH verification",
                )
                providers[path] = opts.get("ref")
    require(providers == PROVIDERS.get(job_id, {}), f"{job_id}: missing or incorrect pinned providers")
    require(tap_uploads == int(job_id in TAP_JOBS), f"{job_id}: wrong number of TAP uploads")
    if job_id in WINDOWS_BUILD_CONSUMERS | {"windows-real-client"}:
        require(shared_build_downloads == 1, f"{job_id}: must download shared Windows build artifact once")
    if job_id == "windows-release":
        require(release_uploads == 1, "windows-release: must upload Windows 发布包与校验和 artifact")


def check_secret_scope(require, raw_json):
    # Mask only the checked provider inputs. A JSON round trip keeps YAML aliases
    # in other positions independently visible.
    workflow = json.loads(raw_json)
    jobs = workflow.get("jobs", {})
    if not isinstance(jobs, dict):
        return
    for job_id in PROVIDERS:
        for step in jobs.get(job_id, {}).get("steps", []):
            opts = step.get("with") or {}
            if step.get("uses") == PROVIDER_CHECKOUT and opts.get("repository") == "liu23zhi/TiKuHelper":
                opts.pop("ssh-key", None)  # check_step_actions validates the full input mapping.
    require(not re.search(r"\bsecrets\b", json.dumps(workflow), re.I), "secrets outside provider checkout")


def check_env_contexts(require, workflow, label):
    wf_env = workflow.get("env") or {}
    if isinstance(wf_env, dict):
        for key, value in wf_env.items():
            require(
                not DISALLOWED_JOB_ENV_CONTEXT_RE.search(str(value)),
                f"{label}: workflow env.{key} must not reference runner/steps/job context",
            )
    for job_id, job in (workflow.get("jobs") or {}).items():
        if not isinstance(job, dict):
            continue
        job_env = job.get("env") or {}
        if isinstance(job_env, dict):
            for key, value in job_env.items():
                require(
                    not DISALLOWED_JOB_ENV_CONTEXT_RE.search(str(value)),
                    f"{label}: {job_id}.env.{key} must not reference runner/steps/job context",
                )


def validate(workflow):
    errors = []

    def require(condition, message):
        if not condition:
            errors.append(message)

    require(bool(CHINESE_RE.search(str(workflow.get("name", "")))), "workflow must have a Chinese display name")
    raw_json = json.dumps(workflow, ensure_ascii=False)
    check_secret_scope(require, raw_json)
    require("self-hosted" not in raw_json.lower(), "joint CI must not require self-hosted runners")
    require("add-windowscapability" not in raw_json.lower(), "joint CI must not invoke Add-WindowsCapability")
    check_env_contexts(require, workflow, "joint")

    events = workflow.get("on", {})
    require(
        isinstance(events, dict) and set(events) == {"push", "pull_request", "workflow_dispatch"},
        "expected only main push, main PR and manual dispatch",
    )
    if isinstance(events, dict):
        for event in ("push", "pull_request"):
            require(events.get(event) == {"branches": ["main"]}, f"{event}: modes must not be path-filtered")
        dispatch = events.get("workflow_dispatch")
        if dispatch not in ({}, "", None):
            inputs = dispatch.get("inputs", {}) if isinstance(dispatch, dict) else {}
            require(set(inputs) <= {"guest_image_rebuild"}, "unexpected workflow_dispatch inputs")

    require(workflow.get("permissions") == {"contents": "read"}, "workflow must be read-only")
    jobs = workflow.get("jobs", {})
    if not isinstance(jobs, dict):
        return errors + ["missing jobs"]
    require(set(jobs) == STACK, f"unexpected joint workflow jobs: {sorted(set(jobs) ^ STACK)}")

    for job_id, job in jobs.items():
        expected_runner = "windows-2025" if job_id in WINDOWS_JOBS else "ubuntu-24.04"
        require(job.get("runs-on") == expected_runner, f"{job_id}: must use fixed {expected_runner} runner")
        require(
            not ({"uses", "permissions", "secrets", "continue-on-error"} & set(job)),
            f"{job_id}: no delegation, privileges or soft failure",
        )
        if job_id != "windows-real-client":
            require("strategy" not in job, f"{job_id}: unexpected strategy matrix")

        if job_id == "joint-gate":
            pass
        elif job_id == "windows-real-client-discovery":
            require("needs" not in job, "windows-real-client-discovery: must not wait on unrelated jobs")
            require(
                SAME_REPO_EXPR in str(job.get("if", "")),
                "windows-real-client-discovery: must gate only on same-repo/non-fork condition",
            )
        elif job_id == "windows-real-client":
            require(
                set(job.get("needs", [])) == {"windows-build", "windows-real-client-discovery"},
                "windows-real-client: must depend on windows-build and windows-real-client-discovery",
            )
            cond = str(job.get("if", ""))
            require(
                SAME_REPO_EXPR in cond
                and "needs.windows-build.result == 'success'" in cond
                and "needs.windows-real-client-discovery.result == 'success'" in cond,
                "windows-real-client: must require same-repo, windows-build success and discovery success",
            )
            require(isinstance(job.get("strategy"), dict) and "matrix" in job["strategy"], "real-client must use matrix")
            job_json = json.dumps(job, ensure_ascii=False)
            require("windows-real-client-injection.ps1" in job_json, "real-client must invoke injection script")
            require("-PanelAllPages" in job_json, "real-client must pass -PanelAllPages")
            job_name = str(job.get("name", ""))
            require(
                " / " not in job_name and "${{ matrix.client }}" in job_name and "${{ matrix.database }}" in job_name,
                "windows-real-client: display name must show client and database without ' / ' truncation",
            )
        elif job_id in WINDOWS_BUILD_CONSUMERS or job_id == "build-guest-image":
            require("if" not in job, f"{job_id}: required job must not be conditional")
            require(job.get("needs") == ["windows-build"], f"{job_id}: must depend on windows-build")
        elif job_id in {"qemu-shutdown-destruct", "qemu-ch552-win-guest"}:
            require("if" not in job, f"{job_id}: required job must not be conditional")
            require(
                set(job.get("needs", [])) == {"windows-build", "build-guest-image"},
                f"{job_id} must wait for both windows-build and build-guest-image",
            )
        else:
            require("if" not in job and "needs" not in job, f"{job_id}: must run unconditionally in parallel")

        check_step_actions(
            require,
            job_id,
            job,
            allow_lfs=(job_id == "windows-real-client"),
            allow_prep_soft_fail=(job_id == "windows-real-client"),
        )

    for name, commands in REQUIRED_RUN.items():
        job = jobs.get(name, {})
        check_commands(require, name, job, commands)

    win_build_text = json.dumps(jobs.get("windows-build", {}), ensure_ascii=False)
    require("proxy-test.exe" in win_build_text, "windows-build must run proxy-test.exe")
    require("Windows 原生测试可执行文件-" in win_build_text, "windows-build must upload shared build artifact")

    win_release = jobs.get("windows-release", {})
    require(
        isinstance(win_release.get("outputs"), dict) and "release-artifact-url" in win_release["outputs"],
        "windows-release must expose release-artifact-url output",
    )

    qemu_win = jobs.get("qemu-shutdown-destruct", {})
    require("fail-on-cache-miss" in json.dumps(qemu_win), "qemu-shutdown-destruct must require guest cache")
    qemu_ch552 = jobs.get("qemu-ch552-win-guest", {})
    require("fail-on-cache-miss" in json.dumps(qemu_ch552), "qemu-ch552-win-guest must require guest cache")

    final = jobs.get("joint-gate", {})
    require(set(final.get("needs", [])) == NEEDS, "gate must wait for all required Linux, Windows and KVM jobs")
    require(final.get("if") in ("always()", "$" + "{{ always() }}"), "gate must run even on failed/skipped needs")
    gate_env = (final.get("steps") or [{}])[0].get("env") or {}
    require(
        gate_env.get("RELEASE_ARTIFACT_URL") == "${{ needs.windows-release.outputs.release-artifact-url }}",
        "joint-gate must read release-artifact-url directly from windows-release",
    )
    gate_run = "\n".join(str(step.get("run", "")) for step in final.get("steps", []))
    for marker in SUMMARY_MARKERS:
        require(marker in gate_run, f"joint-gate summary missing required disclosure: {marker}")
    return errors


def validate_release(workflow):
    """Verification of published archives runs separately from the PR and push gate."""
    if not CHINESE_RE.search(str(workflow.get("name", ""))):
        return ["release: workflow must have a Chinese display name"]
    events = workflow.get("on", {})
    if (
        set(events) != {"workflow_dispatch", "release"}
        or events["release"] != {"types": ["published"]}
        or set(events["workflow_dispatch"].get("inputs", {})) != {"artifact_id"}
        or events["workflow_dispatch"]["inputs"]["artifact_id"].get("required") != "true"
    ):
        return ["release: expected a published release or explicit artifact id"]
    if workflow.get("permissions") != {"contents": "read", "actions": "read"}:
        return ["release: read-only permissions required"]
    jobs = workflow.get("jobs", {})
    job = jobs.get("verify-archive", {})
    steps = job.get("steps", [])
    if (
        set(jobs) != {"verify-archive"}
        or job.get("runs-on") != "ubuntu-24.04"
        or len(steps) != 2
        or any(
            set(item) & {"continue-on-error", "if", "permissions", "secrets", "container", "services"}
            for item in [job, *steps]
        )
    ):
        return ["release: expected one mandatory read-only job"]
    if not CHINESE_RE.search(str(job.get("name", ""))) or any(
        not CHINESE_RE.search(str(step.get("name", ""))) for step in steps
    ):
        return ["release: job and steps must have Chinese display names"]
    checkout, verify = steps
    if not re.fullmatch(r"actions/checkout@[0-9a-f]{40}", checkout.get("uses", "")) or checkout.get("with") != {
        "ref": "main",
        "persist-credentials": "false",
        "sparse-checkout": "scripts/ci/release_archive.py",
        "sparse-checkout-cone-mode": "false",
    }:
        return ["release: only the trusted main verifier may be checked out"]
    if verify.get("run") != "python3 -I -B scripts/ci/release_archive.py" or verify.get("env") != {
        "GH_TOKEN": "${{ github.token }}",
        "ARTIFACT_ID": "${{ inputs.artifact_id }}",
    }:
        return ["release: expected the static verifier with an opaque artifact ID"]
    return []


def main():
    if len(sys.argv) > 2:
        sys.exit("Usage: check-joint-workflow.py [ci.yml]")
    path = Path(sys.argv[1]) if len(sys.argv) == 2 else Path(".github/workflows/ci.yml")
    errors = []
    if path.with_name("ci-linux.yml").exists():
        errors.append("legacy ci-linux.yml must remain removed after merging into ci.yml")
    # BaseLoader keeps YAML 1.1's 'on' as a string, as GitHub Actions does.
    errors += validate(yaml.load(path.read_text(encoding="utf-8"), Loader=yaml.BaseLoader))
    release = path.with_name("release-integrity.yml")
    errors += validate_release(yaml.load(release.read_text(encoding="utf-8"), Loader=yaml.BaseLoader))
    plan = json.loads(MANIFEST.read_text(encoding="utf-8"))
    errors += inventory_errors(plan, candidates())
    for paths in [*plan["suites"].values(), *plan["drivers"].values()]:
        for test_path in paths:
            if not (ROOT / test_path).is_file() or (ROOT / test_path).is_symlink():
                errors.append(f"Missing or redirected input: {test_path}")
    if errors:
        print("Not a valid full joint CI workflow:\n- " + "\n- ".join(errors), file=sys.stderr)
        return 1
    count = sum(map(len, plan["suites"].values()))
    print(f"Selected {count} Node files, {sum(map(len, plan['drivers'].values()))} driver inputs.")
    for item in plan["excluded"]:
        print(f"Not scheduled ({len(item['files'])}): {item['reason']}")
    print("OK: unified single-file Linux/Windows CI, release acceptance, real-client matrix and hosted destruct checks stay mandatory")
    return 0


if __name__ == "__main__":
    sys.exit(main())
