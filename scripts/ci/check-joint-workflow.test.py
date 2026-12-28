#!/usr/bin/env python3
"""Exercise the joint workflow guard and its real aggregate step."""
import copy
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import yaml

HERE = Path(__file__).resolve().parent
WORKFLOWS = HERE.parents[1] / ".github" / "workflows"
MANUAL_STATUS = "Windows 真机测试：待验收（未在 Actions 执行）"
spec = importlib.util.spec_from_file_location("workflow_guard", HERE / "check-joint-workflow.py")
guard = importlib.util.module_from_spec(spec)
spec.loader.exec_module(guard)


class JointWorkflowTest(unittest.TestCase):
    def setUp(self):
        self.workflow = self.load("ci-linux.yml")
        self.windows = self.load("ci.yml")

    @staticmethod
    def load(name):
        return yaml.load((WORKFLOWS / name).read_text(encoding="utf-8"), Loader=yaml.BaseLoader)

    def test_committed_workflows_pass(self):
        self.assertEqual([], guard.validate(self.workflow))
        self.assertEqual([], guard.validate_windows(self.windows))

    def test_only_the_local_fixture_workflow_runs_on_hosted_windows(self):
        for path in sorted((*WORKFLOWS.glob("*.yml"), *WORKFLOWS.glob("*.yaml"))):
            if path.name != "ci.yml":
                for job_id, job in self.load(path.name)["jobs"].items():
                    with self.subTest(path=path.name, job=job_id):
                        self.assertNotIn("windows", str(job.get("runs-on", "")).casefold())

    def test_windows_cannot_be_skipped_or_given_secrets(self):
        changed = copy.deepcopy(self.workflow)
        changed["jobs"]["windows-contract"]["if"] = "false"
        self.assertTrue(guard.validate(changed))
        changed = copy.deepcopy(self.workflow)
        changed["jobs"]["windows-contract"]["secrets"] = "inherit"
        self.assertTrue(guard.validate(changed))
        self.windows["jobs"]["windows-native"]["if"] = "false"
        self.assertTrue(guard.validate_windows(self.windows))

    def test_windows_cannot_accept_direct_dispatch_or_upload_a_bundle(self):
        changed = copy.deepcopy(self.windows)
        changed["on"]["workflow_dispatch"] = {}
        self.assertTrue(guard.validate_windows(changed))
        steps = self.windows["jobs"]["windows-package"]["steps"]
        upload = next(step for step in steps if step.get("uses", "").startswith("actions/upload-artifact@"))
        upload["with"]["path"] = "windows/native-build/release/"
        self.assertTrue(guard.validate_windows(self.windows))

    def test_runner_changes_and_extra_windows_job_fail_guard(self):
        for runner in ("windows-2025", ["self-hosted", "Windows"], "${{ matrix.os }}"):
            with self.subTest(runner=runner):
                workflow = copy.deepcopy(self.workflow)
                workflow["jobs"]["source-checks"]["runs-on"] = runner
                self.assertTrue(guard.validate(workflow))
        workflow = copy.deepcopy(self.workflow)
        workflow["jobs"]["restored-vm"] = {"runs-on": "windows-2025", "steps": []}
        self.assertTrue(guard.validate(workflow))

    def test_all_platform_checks_remain_mandatory(self):
        workflow = copy.deepcopy(self.workflow)
        workflow["jobs"]["joint-gate"]["needs"] = ["source-checks"]
        self.assertTrue(guard.validate(workflow))
        workflow = copy.deepcopy(self.workflow)
        steps = workflow["jobs"]["source-checks"]["steps"]
        coverage = next(step for step in steps if "owned-unit" in step.get("run", ""))
        coverage["if"] = "false"
        self.assertTrue(guard.validate(workflow))

    def test_unassigned_disappeared_duplicate_or_unexplained_test_fails(self):
        plan = json.loads(guard.MANIFEST.read_text(encoding="utf8"))
        files = guard.candidates()
        self.assertEqual([], guard.inventory_errors(plan, files))
        sample = plan["suites"]["extension"][0]
        self.assertTrue(guard.inventory_errors(plan, files | {"scripts/ci/nested/new.test.mjs"}))
        self.assertTrue(guard.inventory_errors(plan, files - {sample}))
        for change in ("duplicate", "omitted", "unexplained", "empty-group", "duplicate-suite"):
            copy_plan = copy.deepcopy(plan)
            if change == "duplicate":
                copy_plan["suites"]["source"].append(sample)
            elif change == "omitted":
                copy_plan["suites"]["extension"].remove(sample)
            elif change == "unexplained":
                copy_plan["excluded"][0]["reason"] = "  "
            elif change == "empty-group":
                copy_plan["suites"]["extension"] = []
            else:
                copy_plan["jobs"]["windows-package"].append("extension")
            self.assertTrue(guard.inventory_errors(copy_plan, files), change)

    def test_required_command_cannot_be_commented_out_or_softened(self):
        for replacement in ("# ", "echo ", "exit 0 # "):
            changed = copy.deepcopy(self.windows)
            step = next(s for s in changed["jobs"]["windows-panels"]["steps"] if
                        s.get("run", "").endswith("mjs panels"))
            step["run"] = replacement + step["run"]
            self.assertTrue(guard.validate_windows(changed))
        self.windows["jobs"]["windows-device-current"]["steps"][-1]["continue-on-error"] = "true"
        self.assertTrue(guard.validate_windows(self.windows))

    def test_current_and_legacy_providers_cannot_be_substituted(self):
        provider = self.windows["jobs"]["windows-device-current"]["steps"][1]["with"]
        provider["ref"] = guard.PROVIDERS["windows-device-legacy"][".d04-owned-provider"]
        self.assertTrue(guard.validate_windows(self.windows))

    def test_real_archive_check_is_read_only(self):
        workflow = self.load("release-integrity.yml")
        self.assertEqual([], guard.validate_release(workflow))
        for key in ("permissions", "steps", "if", "command", "checkout"):
            w = copy.deepcopy(workflow)
            job = w["jobs"]["verify-archive"]
            if key == "permissions":
                w["permissions"]["contents"] = "write"
            elif key == "steps":
                job["steps"].append({"run": "echo extra"})
            elif key == "if":
                job["if"] = "false"
            elif key == "checkout":
                job["steps"][0]["with"]["ref"] = "untrusted"
            else:
                job["steps"][1]["run"] = "echo omitted"
            self.assertTrue(guard.validate_release(w), key)

    def test_actual_gate_fails_closed_and_never_claims_windows_passed(self):
        aggregate = self.workflow["jobs"]["joint-gate"]["steps"][0]["run"]
        script = aggregate.split("python3 - <<'PY'\n", 1)[1].rsplit("\nPY", 1)[0]
        required = ("source-checks", "service-contract", "linux-browser", "windows-contract")
        success = {name: {"result": "success"} for name in required}
        cases = [(success, 0)]
        for name in required:
            cases.append(({key: value for key, value in success.items() if key != name}, 1))
            cases += [({**success, name: {"result": status}}, 1)
                      for status in ("failure", "skipped", "cancelled")]
        cases.append(({**success, "extra": {"result": "success"}}, 1))
        for needs, expected in cases:
            with self.subTest(needs=needs), tempfile.TemporaryDirectory() as tmp:
                summary = Path(tmp) / "summary.md"
                run = subprocess.run(
                    [sys.executable, "-B", "-c", script],
                    env={**os.environ, "REQUIRED_RESULTS": json.dumps(needs), "GITHUB_STEP_SUMMARY": str(summary)},
                    capture_output=True, text=True, check=False,
                )
                self.assertEqual(expected, run.returncode, run.stderr)
                report = summary.read_text(encoding="utf-8")
                self.assertIn(MANUAL_STATUS, report)
                self.assertIn("真实第三方客户端注入 | 未执行", report)
                self.assertIn("破坏性清理及系统关机 | 未执行", report)
                self.assertIn("release-integrity.yml", report)


if __name__ == "__main__":
    unittest.main()
