#!/usr/bin/env python3
"""Check the shape of the joint Linux and first-party Windows CI. Does not execute any workflow step."""
import json
from pathlib import Path
import re
import sys

import yaml

REQUIRED_RUN = {
    "source-checks": (
        "npm run typecheck", "npm run build", "owned-unit", "check-coverage.mjs",
        "check-joint-workflow.py", "check-joint-workflow.test.py",
    ),
    "service-contract": ("three-mode-contract.test.mjs",),
}
WINDOWS_JOB = "windows-contract"
WINDOWS_CALL = {"name": "Windows 第一方回归", "uses": "./.github/workflows/ci.yml"}
WINDOWS_RUN = {
    "windows-browser": (
        "npm ci", "npm run build", "tab-answer-pause.test.mjs", "extension-diagnostics.browser.test.mjs",
        "owned-profiles.browser.test.mjs", "extension-popup-ui.browser.test.mjs",
        "windows-panel-shortcut.browser.test.mjs",
        "extension-agreement-withdrawal.browser.test.mjs", "ordinary-native-settings.browser.test.mjs",
    ),
    "windows-native": (
        "npm ci", "npm run build", "owned-native-contracts.ps1",
        "ordinary-win-agreement.ps1 -TiKuHelperRoot ./.t04-owned-provider",
        "tiku-launcher-native-contract.ps1 -TiKuHelperRoot ./.joint-service",
    ),
    "windows-offline": ("t06-offline/run.ps1",),
    "windows-package": (
        "windows-native-build-payload.test.mjs", "windows-release-package.test.mjs", "windows-build-entry.test.ps1",
    ),
}
NEEDS = set(REQUIRED_RUN) | {WINDOWS_JOB}
STACK = NEEDS | {"joint-gate"}
TAP_UPLOAD = {
    "source-checks": "coverage.tap",
    "windows-browser": "${{ runner.temp }}/windows-browser.tap",
    "windows-package": "${{ runner.temp }}/windows-package.tap",
}
MANUAL_STATUS = "Windows 真机测试：待验收（未在 Actions 执行）"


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
    require(set(jobs) == STACK, "expected two Ubuntu checks, first-party Windows and one shared gate")
    require(jobs.get(WINDOWS_JOB) == WINDOWS_CALL, "Windows must use only the local workflow without inputs or secrets")
    for job_id, job in jobs.items():
        if job_id != WINDOWS_JOB:
            check_jobs(require, job_id, job, "ubuntu-24.04")
    require("secrets." not in json.dumps(workflow).lower(), "joint CI does not require repository secrets")
    final = jobs.get("joint-gate", {})
    require(set(final.get("needs", [])) == NEEDS, "gate must wait for both Ubuntu checks and Windows")
    require(final.get("if") in ("always()", "$" + "{{ always() }}"), "gate must run even on failed/skipped needs")
    require(any(MANUAL_STATUS in step.get("run", "") for step in final.get("steps", [])),
            "gate summary must mark Windows physical-device testing as pending")
    for name, commands in REQUIRED_RUN.items():
        job = jobs.get(name, {})
        require("if" not in job, f"{name}: conditional gate")
        check_commands(require, name, job, commands)
    return errors


def check_commands(require, name, job, commands):
    runs = "\n".join(str(step.get("run", "")) for step in job.get("steps", []))
    for command in commands:
        require(command in runs, f"{name}: missing required check {command}")


def check_jobs(require, job_id, job, runner):
    require(job.get("runs-on") == runner, f"{job_id}: must use the fixed {runner} runner")
    require(not ({"uses", "permissions", "secrets", "continue-on-error", "strategy"} & set(job)),
            f"{job_id}: no delegation, privileges, matrix or soft failure")
    uploads = 0
    for step in job.get("steps", []):
        action = step.get("uses", "")
        require("continue-on-error" not in step, f"{job_id}: no soft failure")
        require(not action or bool(re.fullmatch(r"actions/(checkout|setup-node|setup-go|upload-artifact)@[0-9a-f]{40}", action)),
                f"{job_id}: only pinned official actions")
        opts = step.get("with", {})
        if action.startswith("actions/upload-artifact@"):
            uploads += 1
            require(job_id in TAP_UPLOAD and opts.get("path") == TAP_UPLOAD.get(job_id),
                    f"{job_id}: only the expected TAP log may be uploaded")
            require(step.get("if") == "${{ !cancelled() }}", f"{job_id}: keep TAP even after a failed test")
        else:
            require("if" not in step, f"{job_id}: required steps must not be skipped")
        if action.startswith("actions/checkout@"):
            require(opts.get("persist-credentials") == "false"
                    and not ({"lfs", "submodules", "token", "ssh-key"} & set(opts)),
                    f"{job_id}: checkout source only, without credentials or external assets")
            if "repository" in opts:
                require(job_id in {"service-contract", "windows-native"}
                        and opts["repository"] == "liu23zhi/TiKuHelper"
                        and bool(re.fullmatch(r"[0-9a-f]{40}", opts.get("ref", ""))),
                        f"{job_id}: external checkout must use a pinned first-party service")
    require(uploads == int(job_id in TAP_UPLOAD), f"{job_id}: wrong number of TAP uploads")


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
    require(set(jobs) == set(WINDOWS_RUN), "Windows: expected only the four first-party fixture jobs")
    for job_id, commands in WINDOWS_RUN.items():
        job = jobs.get(job_id, {})
        require(not ({"if", "needs"} & set(job)), f"{job_id}: no conditional lanes or sibling dependencies")
        check_jobs(require, job_id, job, "windows-2025")
        check_commands(require, job_id, job, commands)
    return errors


def main():
    if len(sys.argv) > 3:
        sys.exit("Usage: check-joint-workflow.py [joint.yml [windows.yml]]")
    path = Path(sys.argv[1]) if len(sys.argv) >= 2 else Path(".github/workflows/ci-linux.yml")
    windows = Path(sys.argv[2]) if len(sys.argv) == 3 else path.with_name("ci.yml")
    # BaseLoader keeps YAML 1.1's 'on' as a string, as GitHub Actions does.
    errors = validate(yaml.load(path.read_text(encoding="utf-8"), Loader=yaml.BaseLoader))
    errors += validate_windows(yaml.load(windows.read_text(encoding="utf-8"), Loader=yaml.BaseLoader))
    if errors:
        print("Not a joint first-party workflow:\n- " + "\n- ".join(errors), file=sys.stderr)
        return 1
    print("OK: Linux and first-party Windows checks stay mandatory; physical-device acceptance remains separate")
    return 0


if __name__ == "__main__":
    sys.exit(main())
