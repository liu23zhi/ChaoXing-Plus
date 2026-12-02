#!/usr/bin/env python3
"""Exercise the Ubuntu workflow guard and its real aggregate step."""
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
        self.workflow = yaml.load((WORKFLOWS / "ci-linux.yml").read_text(encoding="utf-8"), Loader=yaml.BaseLoader)

    def test_committed_workflow_passes(self):
        self.assertEqual([], guard.validate(self.workflow))

    def test_no_committed_workflow_runs_on_hosted_windows(self):
        for path in sorted((*WORKFLOWS.glob("*.yml"), *WORKFLOWS.glob("*.yaml"))):
            workflow = yaml.load(path.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
            for job_id, job in workflow["jobs"].items():
                with self.subTest(path=path.name, job=job_id):
                    self.assertNotIn("windows", str(job.get("runs-on", "")).casefold())

    def test_runner_changes_and_extra_windows_job_fail_guard(self):
        for runner in ("windows-2025", ["self-hosted", "Windows"], "${{ matrix.os }}"):
            with self.subTest(runner=runner):
                workflow = copy.deepcopy(self.workflow)
                workflow["jobs"]["source-checks"]["runs-on"] = runner
                self.assertTrue(guard.validate(workflow))
        workflow = copy.deepcopy(self.workflow)
        workflow["jobs"]["restored-vm"] = {"runs-on": "windows-2025", "steps": []}
        self.assertTrue(guard.validate(workflow))

    def test_both_ubuntu_checks_remain_mandatory(self):
        workflow = copy.deepcopy(self.workflow)
        workflow["jobs"]["joint-gate"]["needs"] = ["source-checks"]
        self.assertTrue(guard.validate(workflow))
        workflow = copy.deepcopy(self.workflow)
        workflow["jobs"]["source-checks"]["steps"][-1]["if"] = "false"
        self.assertTrue(guard.validate(workflow))

    def test_actual_gate_fails_closed_and_never_claims_windows_passed(self):
        aggregate = self.workflow["jobs"]["joint-gate"]["steps"][0]["run"]
        script = aggregate.split("python3 - <<'PY'\n", 1)[1].rsplit("\nPY", 1)[0]
        success = {"source-checks": {"result": "success"}, "service-contract": {"result": "success"}}
        cases = [(success, 0), ({"source-checks": {"result": "success"}}, 1)]
        cases += [({**success, "service-contract": {"result": status}}, 1)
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
                self.assertIn(MANUAL_STATUS, summary.read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
