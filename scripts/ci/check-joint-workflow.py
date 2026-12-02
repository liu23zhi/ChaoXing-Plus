#!/usr/bin/env python3
"""Check the shape of the joint Ubuntu CI. Does not execute any workflow step."""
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
STACK = set(REQUIRED_RUN) | {"joint-gate"}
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
    require(set(jobs) == STACK, "expected two Ubuntu first-party checks and one shared gate")
    for job_id, job in jobs.items():
        require(job.get("runs-on") == "ubuntu-24.04", f"{job_id}: must use the fixed Ubuntu runner")
        require("uses" not in job and "permissions" not in job and "secrets" not in job,
                f"{job_id}: no delegated workflow or privilege override")
        require("continue-on-error" not in job, f"{job_id}: cannot mask a job failure")
        for step in job.get("steps", []):
            require("if" not in step and "continue-on-error" not in step,
                    f"{job_id}: required steps must not be skipped or soft-fail")
            action = step.get("uses")
            if action:
                require(bool(re.fullmatch(r"actions/(checkout|setup-node|setup-go)@[0-9a-f]{40}", action)),
                        f"{job_id}: only pinned official setup/checkout actions")
            if action and action.startswith("actions/checkout@"):
                opts = step.get("with", {})
                require(opts.get("persist-credentials") == "false" and not ({"lfs", "submodules"} & set(opts)),
                        f"{job_id}: checkout source only, without credentials or external assets")
                if "repository" in opts:
                    require(job_id == "service-contract" and opts["repository"] == "liu23zhi/TiKuHelper"
                            and bool(re.fullmatch(r"[0-9a-f]{40}", opts.get("ref", ""))),
                            "service fixture must use a pinned first-party checkout")
    require("secrets." not in json.dumps(workflow).lower(), "joint CI does not require repository secrets")
    final = jobs.get("joint-gate", {})
    require(set(final.get("needs", [])) == set(REQUIRED_RUN), "gate must wait for both Ubuntu checks")
    require(final.get("if") in ("always()", "$" + "{{ always() }}"), "gate must run even on failed/skipped needs")
    require(any(MANUAL_STATUS in step.get("run", "") for step in final.get("steps", [])),
            "gate summary must mark Windows physical-device testing as pending")
    for name, commands in REQUIRED_RUN.items():
        job = jobs.get(name, {})
        require("if" not in job, f"{name}: conditional gate")
        runs = "\n".join(str(step.get("run", "")) for step in job.get("steps", []))
        for command in commands:
            require(command in runs, f"{name}: missing required check {command}")
    return errors


def main():
    path = Path(sys.argv[1]) if len(sys.argv) == 2 else Path(".github/workflows/ci-linux.yml")
    # BaseLoader keeps YAML 1.1's 'on' as a string, as GitHub Actions does.
    errors = validate(yaml.load(path.read_text(encoding="utf-8"), Loader=yaml.BaseLoader))
    if errors:
        print("Not a joint first-party workflow:\n- " + "\n- ".join(errors), file=sys.stderr)
        return 1
    print("OK: joint Ubuntu checks stay mandatory; Windows awaits physical-device acceptance")
    return 0


if __name__ == "__main__":
    sys.exit(main())
