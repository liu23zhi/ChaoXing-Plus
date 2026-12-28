#!/usr/bin/env python3
"""Check the shape of the joint Linux and first-party Windows CI. Does not execute any workflow step."""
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
REQUIRED_RUN = {
    "source-checks": (*BUILD, "python3 -B scripts/ci/release-archive.test.py", "node scripts/ci/owned-unit.mjs",
                      'node scripts/ci/check-coverage.mjs "$RUNNER_TEMP/cx-ci/source.tap"',
                      "/usr/bin/python3 -B scripts/ci/check-joint-workflow.py .github/workflows/ci-linux.yml .github/workflows/ci.yml",
                      "/usr/bin/python3 -B scripts/ci/check-joint-workflow.test.py"),
    "service-contract": ("npm ci", RUN_SUITE + "legacy-service", RUN_SUITE + "current-service"),
    "linux-browser": (*BUILD, "go mod download", "bash scripts/ci/t08-ordinary-browser-linux.sh --all"),
}
WINDOWS_JOB = "windows-contract"
WINDOWS_CALL = {"name": "Windows 第一方回归", "uses": "./.github/workflows/ci.yml"}
WINDOWS_RUN = {
    "windows-browser": (*BUILD, RUN_SUITE + "extension"),
    "windows-panels": (*WEB_ASSETS, RUN_SUITE + "panels"),
    "windows-content": (*WEB_ASSETS, RUN_SUITE + "content"),
    "windows-native": (*BUILD, WIN + "owned-native-contracts.ps1",
                       WIN + "ordinary-win-agreement.ps1 -TiKuHelperRoot ./.t04-owned-provider",
                       WIN + "tiku-launcher-native-contract.ps1 -TiKuHelperRoot ./.joint-service"),
    "windows-modules": ("npm ci", "npm run build:windows", WIN + "owned-windows-modules.ps1",
                        RUN_SUITE + "modules", RUN_SUITE + "artifact"),
    "windows-offline": (WIN + "t06-offline/run.ps1",),
    "windows-package": ("npm ci", RUN_SUITE + "package", WIN + "windows-build-entry.test.ps1"),
}
for profile in ("legacy", "current"):
    WINDOWS_RUN["windows-device-" + profile] = (
        WIN + "d04-winhttp/test-hosted-cleanup.ps1",
        WIN + "d04-winhttp/test-hosted.ps1 -ProviderProfile " + profile,
    )
NEEDS = set(REQUIRED_RUN) | {WINDOWS_JOB}
STACK = NEEDS | {"joint-gate"}
TAP_JOBS = (set(REQUIRED_RUN) | set(WINDOWS_RUN)) - {
    "windows-offline", "windows-device-legacy", "windows-device-current",
}
CURRENT = "a04db1d49b72ecc1c8c53ffe8162c28a99fd395c"
PROVIDERS = {
    "service-contract": {".joint-service": "56acb76dc6a92b875abf26781bfab44e787a3880", ".current-service": CURRENT},
    "linux-browser": {".current-service": CURRENT},
    "windows-native": {".joint-service": "724b497a03ad6b8d27377cd437e440007de70341",
                       ".t04-owned-provider": "323227b75fa8ae2151a5f0cb361d1006a6c1aa2a"},
    "windows-device-legacy": {".d04-owned-provider": "82a8017e48d9051a13f878691bd188b70ab254d8"},
    "windows-device-current": {".d04-owned-provider": CURRENT},
}
MANUAL_STATUS = "Windows 真机测试：待验收（未在 Actions 执行）"

def candidates():
    # Discovery is deliberately read-only. Never run files just because they match a glob.
    paths = subprocess.check_output(["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
                                    cwd=ROOT).decode().split("\0")
    return {p for p in paths if (
        re.fullmatch(r"scripts/(?:.*/)?(?:[^/]+\.(?:test|spec|browser)\.(?:[cm]?[jt]sx?|py|ps1|sh)|[^/]+_test\.go|test-[^/]+\.ps1)", p)
        or re.fullmatch(r"windows/.*/tests/[^/]+\.c", p)
    )}


def inventory_errors(plan, available):
    errors = []
    suites, drivers, jobs = (plan[name] for name in ("suites", "drivers", "jobs"))
    if set(jobs) != TAP_JOBS or set(drivers) != {"workflow", "contracts", "device", "modules", "package"}:
        errors.append("inventory job or driver group is missing or unknown")
    scheduled = [key for keys in jobs.values() for key in keys]
    if sorted(scheduled) != sorted(suites) or not all(jobs.values()):
        errors.append("every suite must be assigned to exactly one job")
    if "scripts/ci/extension-release.test.mjs" not in suites.get("source", []) or (
            "scripts/ci/release-archive.test.py" not in drivers.get("workflow", [])):
        errors.append("release verification must remain in required checks")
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
        all_files.extend(entry["files"])
    for label, paths in (("unassigned", available - set(all_files)), ("missing", set(all_files) - available),
                         ("duplicate", {p for p,n in Counter(all_files).items() if n > 1})):
        if paths:
            errors.append(f"{label} tests: " + ", ".join(sorted(paths)))
    return errors


def validate(workflow):
    errors = []

    def require(condition, message):
        if not condition:
            errors.append(message)

    events = workflow.get("on", {})
    require(isinstance(events, dict) and set(events) == {"push", "pull_request", "workflow_dispatch"},
            "expected only main push, main PR and input-free manual dispatch")
    if isinstance(events, dict):
        for event in ("push", "pull_request"):
            require(events.get(event) == {"branches": ["main"]}, f"{event}: modes must not be path-filtered")
        require(events.get("workflow_dispatch") in ({}, "", None), "no dispatch input for third-party clients")
    require(workflow.get("permissions") == {"contents": "read"}, "workflow must be read-only")
    jobs = workflow.get("jobs", {})
    if not isinstance(jobs, dict):
        return errors + ["missing jobs"]
    require(set(jobs) == STACK, "unexpected joint workflow jobs")
    require(jobs.get(WINDOWS_JOB) == WINDOWS_CALL, "Windows must use only the local workflow without inputs or secrets")
    for job_id, job in jobs.items():
        if job_id != WINDOWS_JOB:
            check_jobs(require, job_id, job, "ubuntu-24.04")
    require("secrets." not in json.dumps(workflow).lower(), "joint CI does not require repository secrets")
    final = jobs.get("joint-gate", {})
    require(set(final.get("needs", [])) == NEEDS, "gate must wait for all Ubuntu checks and Windows")
    require(final.get("if") in ("always()", "$" + "{{ always() }}"), "gate must run even on failed/skipped needs")
    require(any(MANUAL_STATUS in step.get("run", "") for step in final.get("steps", [])),
            "gate summary must mark Windows physical-device testing as pending")
    for name, commands in REQUIRED_RUN.items():
        job = jobs.get(name, {})
        require("if" not in job, f"{name}: conditional gate")
        check_commands(require, name, job, commands)
    return errors


def check_commands(require, name, job, commands):
    lines = [line.strip() for step in job.get("steps", []) for line in str(step.get("run", "")).splitlines()]
    if name in TAP_JOBS:
        commands = (*commands, RUN_SUITE + "--verify " + name)
    for command in commands:
        require(lines.count(command) == 1, f"{name}: expected one direct invocation of {command}")
    if name in TAP_JOBS and RUN_SUITE + "--verify " + name in lines:
        require(lines[-1] == RUN_SUITE + "--verify " + name, f"{name}: verify results after every test")


def check_jobs(require, job_id, job, runner):
    require(job.get("runs-on") == runner, f"{job_id}: must use the fixed {runner} runner")
    require(not ({"uses", "permissions", "secrets", "continue-on-error", "strategy"} & set(job)),
            f"{job_id}: no delegation, privileges, matrix or soft failure")
    uploads = 0
    providers = {}
    for step in job.get("steps", []):
        action = step.get("uses", "")
        require("continue-on-error" not in step, f"{job_id}: no soft failure")
        require(not action or bool(re.fullmatch(r"actions/(checkout|setup-node|setup-go|upload-artifact)@[0-9a-f]{40}", action)),
                f"{job_id}: only pinned official actions")
        opts = step.get("with", {})
        if action.startswith("actions/upload-artifact@"):
            uploads += 1
            paths = ["${{ runner.temp }}/cx-ci/*.tap"]
            if job_id == "windows-modules":
                paths.append("${{ runner.temp }}/cx-ci/build.json")
            require(job_id in TAP_JOBS and opts.get("path", "").splitlines() == paths
                    and opts.get("if-no-files-found") == "error"
                    and opts.get("name") == job_id + "-report",
                    f"{job_id}: upload only file-level TAP reports and approved build metadata")
            require(step.get("if") == "${{ !cancelled() }}", f"{job_id}: keep TAP even after a failed test")
        else:
            require("if" not in step, f"{job_id}: required steps must not be skipped")
        if action.startswith("actions/checkout@"):
            require(opts.get("persist-credentials") == "false"
                    and not ({"lfs", "submodules", "token", "ssh-key"} & set(opts)),
                    f"{job_id}: checkout source only, without credentials or external assets")
            if "repository" in opts:
                providers[opts.get("path")] = opts.get("ref")
                require(job_id in PROVIDERS
                        and opts["repository"] == "liu23zhi/TiKuHelper"
                        and bool(re.fullmatch(r"[0-9a-f]{40}", opts.get("ref", ""))),
                        f"{job_id}: external checkout must use a pinned first-party service")
    require(providers == PROVIDERS.get(job_id, {}), f"{job_id}: missing or incorrect pinned providers")
    require(uploads == int(job_id in TAP_JOBS), f"{job_id}: wrong number of TAP uploads")


def validate_windows(workflow):
    errors = []

    def require(condition, message):
        if not condition:
            errors.append(message)

    require(workflow.get("on") == {"workflow_call": {}}, "Windows: only input-free reusable calls")
    require(workflow.get("permissions") == {"contents": "read"}, "Windows: read-only permissions")
    require(not re.search(r"\b(?:secrets|vars)\.", json.dumps(workflow), flags=re.IGNORECASE),
            "Windows: no repository secrets or external configuration")
    jobs = workflow.get("jobs")
    if not isinstance(jobs, dict):
        return errors + ["Windows: missing jobs"]
    require(set(jobs) == set(WINDOWS_RUN), "Windows: unexpected first-party checks")
    for job_id, commands in WINDOWS_RUN.items():
        job = jobs.get(job_id, {})
        require(not ({"if", "needs"} & set(job)), f"{job_id}: no conditional lanes or sibling dependencies")
        check_jobs(require, job_id, job, "windows-2025")
        check_commands(require, job_id, job, commands)
    return errors


def validate_release(workflow):
    """Verification of published archives runs separately from the PR and push gate."""
    events = workflow.get("on", {})
    if (set(events) != {"workflow_dispatch", "release"}
            or events["release"] != {"types": ["published"]}
            or set(events["workflow_dispatch"].get("inputs", {})) != {"artifact_id"}
            or events["workflow_dispatch"]["inputs"]["artifact_id"].get("required") != "true"):
        return ["release: expected a published release or explicit artifact id"]
    if workflow.get("permissions") != {"contents": "read", "actions": "read"}:
        return ["release: read-only permissions required"]
    jobs = workflow.get("jobs", {})
    job = jobs.get("verify-archive", {})
    steps = job.get("steps", [])
    if (set(jobs) != {"verify-archive"} or job.get("runs-on") != "ubuntu-24.04" or len(steps) != 2
            or any(set(item) & {"continue-on-error", "if", "permissions", "secrets", "container", "services"}
                   for item in [job, *steps])):
        return ["release: expected one mandatory read-only job"]
    checkout, verify = steps
    if (not re.fullmatch(r"actions/checkout@[0-9a-f]{40}", checkout.get("uses", "")) or
            checkout.get("with") != {"ref": "main", "persist-credentials": "false",
                                    "sparse-checkout": "scripts/ci/release_archive.py",
                                    "sparse-checkout-cone-mode": "false"}):
        return ["release: only the trusted main verifier may be checked out"]
    if (verify.get("run") != "python3 -I -B scripts/ci/release_archive.py"
            or verify.get("env") != {"GH_TOKEN": "${{ github.token }}", "ARTIFACT_ID": "${{ inputs.artifact_id }}"}):
        return ["release: expected the static verifier with an opaque artifact ID"]
    return []


def main():
    if len(sys.argv) > 3:
        sys.exit("Usage: check-joint-workflow.py [joint.yml [windows.yml]]")
    path = Path(sys.argv[1]) if len(sys.argv) >= 2 else Path(".github/workflows/ci-linux.yml")
    windows = Path(sys.argv[2]) if len(sys.argv) == 3 else path.with_name("ci.yml")
    # BaseLoader keeps YAML 1.1's 'on' as a string, as GitHub Actions does.
    errors = validate(yaml.load(path.read_text(encoding="utf-8"), Loader=yaml.BaseLoader))
    errors += validate_windows(yaml.load(windows.read_text(encoding="utf-8"), Loader=yaml.BaseLoader))
    release = path.with_name("release-integrity.yml")
    errors += validate_release(yaml.load(release.read_text(encoding="utf-8"), Loader=yaml.BaseLoader))
    plan = json.loads(MANIFEST.read_text(encoding="utf-8"))
    errors += inventory_errors(plan, candidates())
    for paths in [*plan["suites"].values(), *plan["drivers"].values()]:
        for test_path in paths:
            if not (ROOT / test_path).is_file() or (ROOT / test_path).is_symlink():
                errors.append(f"Missing or redirected input: {test_path}")
    if errors:
        print("Not a joint first-party workflow:\n- " + "\n- ".join(errors), file=sys.stderr)
        return 1
    count = sum(map(len, plan["suites"].values()))
    print(f"Selected {count} Node files, {sum(map(len, plan['drivers'].values()))} driver inputs.")
    for item in plan["excluded"]:
        print(f"Not scheduled ({len(item['files'])}): {item['reason']}")
    print("OK: Linux and first-party Windows checks stay mandatory; physical-device acceptance remains separate")
    return 0


if __name__ == "__main__":
    sys.exit(main())
