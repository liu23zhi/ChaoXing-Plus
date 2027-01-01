#!/usr/bin/env python3
"""Exercise the full joint workflow guard and its real aggregate gate step."""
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

    def test_job_or_workflow_env_cannot_reference_runner_context(self):
        changed = copy.deepcopy(self.workflow)
        changed["jobs"]["build-guest-image"]["env"]["BAD_PATH"] = "${{ runner.temp }}/foo"
        self.assertTrue(guard.validate(changed))
        win = copy.deepcopy(self.windows)
        win["jobs"]["windows-release"]["env"]["BAD_PATH"] = "${{ runner.temp }}/bar"
        self.assertTrue(guard.validate_windows(win))

    def test_no_workflow_uses_self_hosted_runners(self):
        for path in sorted((*WORKFLOWS.glob("*.yml"), *WORKFLOWS.glob("*.yaml"))):
            loaded = self.load(path.name)
            for job_id, job in (loaded.get("jobs") or {}).items():
                with self.subTest(path=path.name, job=job_id):
                    self.assertNotIn("self-hosted", str(job.get("runs-on", "")).casefold())
            with self.subTest(path=path.name):
                self.assertNotIn("self-hosted", json.dumps(loaded, ensure_ascii=False).casefold())

    def test_windows_cannot_be_skipped_or_inherit_secrets(self):
        changed = copy.deepcopy(self.workflow)
        changed["jobs"]["windows-contract"]["if"] = "false"
        self.assertTrue(guard.validate(changed))
        changed = copy.deepcopy(self.workflow)
        changed["jobs"]["windows-contract"]["secrets"] = "inherit"
        self.assertTrue(guard.validate(changed))
        self.windows["jobs"]["windows-native"]["if"] = "false"
        self.assertTrue(guard.validate_windows(self.windows))
        self.windows["jobs"]["windows-release"]["if"] = "false"
        self.assertTrue(guard.validate_windows(self.windows))

    def test_private_checkout_requires_exact_pins_and_strict_ssh(self):
        for workflow, validate in [(self.workflow, guard.validate), (self.windows, guard.validate_windows)]:
            for job_id in guard.PROVIDERS.keys() & workflow["jobs"].keys():
                steps = workflow["jobs"][job_id]["steps"]
                for i, step in enumerate(steps):
                    if "repository" not in step.get("with", {}):
                        continue
                    for key, value in [
                        ("repository", "other/project"), ("ref", "main"), ("path", "another-folder"),
                        ("ssh-key", "${{ secrets.OTHER }}"), ("ssh-strict", "false"),
                        ("persist-credentials", "true"), ("github-server-url", "https://example.org"),
                    ]:
                        with self.subTest(job=job_id, step=i, key=key):
                            changed = copy.deepcopy(workflow)
                            changed["jobs"][job_id]["steps"][i]["with"][key] = value
                            self.assertTrue(validate(changed))
                changed = copy.deepcopy(workflow)
                changed["jobs"][job_id]["steps"][0]["with"]["ssh-key"] = guard.PROVIDER_KEY
                self.assertTrue(validate(changed))

    def test_deploy_key_is_limited_to_provider_checkouts_and_the_reusable_call(self):
        for workflow, validate in [(self.workflow, guard.validate), (self.windows, guard.validate_windows)]:
            for value in [guard.PROVIDER_KEY, "${{ secrets['OTHER'] }}", "${{ toJSON(secrets) }}"]:
                changed = copy.deepcopy(workflow)
                changed["env"] = {"UNRELATED": value}
                self.assertTrue(validate(changed))
        call = self.workflow["jobs"]["windows-contract"]
        call["secrets"]["EXTRA"] = "${{ secrets.EXTRA }}"
        self.assertTrue(guard.validate(self.workflow))
        del self.windows["on"]["workflow_call"]["secrets"]
        self.assertTrue(guard.validate_windows(self.windows))

    def test_windows_cannot_accept_direct_dispatch_or_drop_release_artifact(self):
        changed = copy.deepcopy(self.windows)
        changed["on"]["workflow_dispatch"] = {}
        self.assertTrue(guard.validate_windows(changed))
        changed = copy.deepcopy(self.windows)
        steps = changed["jobs"]["windows-release"]["steps"]
        changed["jobs"]["windows-release"]["steps"] = [
            s for s in steps if (s.get("with") or {}).get("name") != "Windows 发布包与校验和"
        ]
        self.assertTrue(guard.validate_windows(changed))

    def test_intermediate_artifacts_stay_slim_and_short_lived(self):
        changed = copy.deepcopy(self.workflow)
        build_upload = next(
            s for s in changed["jobs"]["windows-build"]["steps"]
            if s.get("uses", "").startswith("actions/upload-artifact@")
        )
        build_upload["with"]["path"] = "dist/\ndist-windows/\nwindows/native-build/\n"
        self.assertTrue(guard.validate(changed))

        changed = copy.deepcopy(self.workflow)
        build_upload = next(
            s for s in changed["jobs"]["windows-build"]["steps"]
            if s.get("uses", "").startswith("actions/upload-artifact@")
        )
        build_upload["with"]["retention-days"] = "7"
        self.assertTrue(guard.validate(changed))

        win = copy.deepcopy(self.windows)
        real_upload = next(
            s for s in win["jobs"]["windows-real-client"]["steps"]
            if s.get("uses", "").startswith("actions/upload-artifact@")
        )
        real_upload["with"]["compression-level"] = "0"
        self.assertTrue(guard.validate_windows(win))

    def test_runner_changes_and_self_hosted_fail_guard(self):
        for runner in ("windows-2025", ["self-hosted", "Windows"], "${{ matrix.os }}"):
            with self.subTest(runner=runner):
                workflow = copy.deepcopy(self.workflow)
                workflow["jobs"]["source-checks"]["runs-on"] = runner
                self.assertTrue(guard.validate(workflow))
        for runner in (["self-hosted", "windows", "cx-exam"], "${{ vars.REAL_CLIENT_RUNNER }}"):
            with self.subTest(runner=runner):
                win = copy.deepcopy(self.windows)
                win["jobs"]["windows-real-client"]["runs-on"] = runner
                self.assertTrue(guard.validate_windows(win))

    def test_all_platform_and_destruct_checks_remain_mandatory(self):
        workflow = copy.deepcopy(self.workflow)
        workflow["jobs"]["joint-gate"]["needs"] = ["source-checks"]
        self.assertTrue(guard.validate(workflow))
        workflow = copy.deepcopy(self.workflow)
        workflow["jobs"]["qemu-shutdown-destruct"]["if"] = "false"
        self.assertTrue(guard.validate(workflow))
        workflow = copy.deepcopy(self.workflow)
        workflow["jobs"]["kvm-probe"]["continue-on-error"] = "true"
        self.assertTrue(guard.validate(workflow))

    def test_unassigned_disappeared_duplicate_or_excluded_mjs_fails(self):
        plan = json.loads(guard.MANIFEST.read_text(encoding="utf8"))
        files = guard.candidates()
        self.assertEqual([], guard.inventory_errors(plan, files))
        sample = plan["suites"]["extension"][0]
        self.assertTrue(guard.inventory_errors(plan, files | {"scripts/ci/nested/new.test.mjs"}))
        self.assertTrue(guard.inventory_errors(plan, files - {sample}))
        for change in ("duplicate", "omitted", "unexplained", "empty-group", "duplicate-suite", "excluded-mjs"):
            copy_plan = copy.deepcopy(plan)
            if change == "duplicate":
                copy_plan["suites"]["source"].append(sample)
            elif change == "omitted":
                copy_plan["suites"]["extension"].remove(sample)
            elif change == "unexplained":
                copy_plan["excluded"][0]["reason"] = "  "
            elif change == "empty-group":
                copy_plan["suites"]["extension"] = []
            elif change == "duplicate-suite":
                copy_plan["jobs"]["windows-package"].append("extension")
            else:
                copy_plan["suites"]["extension"].remove(sample)
                copy_plan["excluded"][0]["files"].append(sample)
            self.assertTrue(guard.inventory_errors(copy_plan, files), change)

    def test_required_command_cannot_be_commented_out_or_softened(self):
        for replacement in ("# ", "echo ", "exit 0 # "):
            changed = copy.deepcopy(self.windows)
            step = next(
                s for s in changed["jobs"]["windows-panels"]["steps"] if s.get("run", "").endswith("mjs panels")
            )
            step["run"] = replacement + step["run"]
            self.assertTrue(guard.validate_windows(changed))
        self.windows["jobs"]["windows-device-current"]["steps"][-1]["continue-on-error"] = "true"
        self.assertTrue(guard.validate_windows(self.windows))
        changed = copy.deepcopy(self.windows)
        changed["jobs"]["windows-wiring-probe"]["continue-on-error"] = "true"
        self.assertTrue(guard.validate_windows(changed))

    def test_second_native_script_cannot_mask_first_failure(self):
        steps = self.windows["jobs"]["windows-native"]["steps"]
        native = "./scripts/ci/owned-native-contracts.ps1"
        step = next(step for step in steps if native in step.get("run", "").splitlines())
        self.assertEqual(step["shell"], "pwsh")
        self.assertEqual(step["run"].splitlines(), [
            native,
            "$nativeExit = $LASTEXITCODE",
            native + " -IsolatedLauncherDiagnosticOnly",
            "$diagnosticExit = $LASTEXITCODE",
            "if ($nativeExit -ne 0) { exit $nativeExit }",
            "exit $diagnosticExit",
        ])

    def test_current_and_legacy_providers_cannot_be_substituted(self):
        provider = self.windows["jobs"]["windows-device-current"]["steps"][1]["with"]
        provider["ref"] = guard.PROVIDERS["windows-device-legacy"][".d04-owned-provider"]
        self.assertTrue(guard.validate_windows(self.windows))

    def test_browser_fixture_and_service_contract_keep_their_own_provider_versions(self):
        for job in ("linux-browser", "service-contract"):
            changed = copy.deepcopy(self.workflow)
            opts = next(s["with"] for s in changed["jobs"][job]["steps"]
                        if (s.get("with") or {}).get("path") == ".current-service")
            other = "linux-browser" if job == "service-contract" else "service-contract"
            opts["ref"] = guard.PROVIDERS[other][".current-service"]
            self.assertTrue(guard.validate(changed))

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

    def test_actual_gate_fails_closed_and_reports_all_acceptance_scopes(self):
        aggregate = self.workflow["jobs"]["joint-gate"]["steps"][0]["run"]
        script = aggregate.split("python3 - <<'PY'\n", 1)[1].rsplit("\nPY", 1)[0]
        required = sorted(guard.NEEDS)
        success = {name: {"result": "success"} for name in required}
        cases = [(success, 0)]
        for name in required:
            cases.append(({key: value for key, value in success.items() if key != name}, 1))
            cases += [
                ({**success, name: {"result": status}}, 1)
                for status in ("failure", "skipped", "cancelled")
            ]
        cases.append(({**success, "extra": {"result": "success"}}, 1))
        for needs, expected in cases:
            with self.subTest(needs=needs), tempfile.TemporaryDirectory() as tmp:
                summary = Path(tmp) / "summary.md"
                run = subprocess.run(
                    [sys.executable, "-B", "-c", script],
                    env={
                        **os.environ,
                        "REQUIRED_RESULTS": json.dumps(needs),
                        "RELEASE_ARTIFACT_URL": "https://example.invalid/artifact/1",
                        "RUN_REAL_CLIENT": "true",
                        "GITHUB_STEP_SUMMARY": str(summary),
                    },
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(expected, run.returncode, run.stderr)
                report = summary.read_text(encoding="utf-8")
                for marker in guard.SUMMARY_MARKERS:
                    self.assertIn(marker, report)
                self.assertIn("release-integrity.yml", report)
                self.assertIn("https://example.invalid/artifact/1", report)
                if expected == 0:
                    self.assertIn("真实第三方客户端注入（3 客户端 × 2 数据库） | 通过", report)
                    self.assertIn("破坏性清理与真重启关机自毁（四层全托管） | 通过", report)

        # Fork PR disclosure keeps real-client explicitly marked as fork-skipped without hiding failures.
        with tempfile.TemporaryDirectory() as tmp:
            summary = Path(tmp) / "fork-summary.md"
            run = subprocess.run(
                [sys.executable, "-B", "-c", script],
                env={
                    **os.environ,
                    "REQUIRED_RESULTS": json.dumps(success),
                    "RELEASE_ARTIFACT_URL": "",
                    "RUN_REAL_CLIENT": "false",
                    "GITHUB_STEP_SUMMARY": str(summary),
                },
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(0, run.returncode, run.stderr)
            self.assertIn("外部 fork PR 跳过", summary.read_text(encoding="utf-8"))

    def test_rejects_unnamed_or_english_only_steps(self):
        changed = copy.deepcopy(self.windows)
        changed["jobs"]["windows-browser"]["steps"][0].pop("name", None)
        self.assertTrue(any("Chinese display name" in err for err in guard.validate_windows(changed)))
        english = copy.deepcopy(self.workflow)
        english["jobs"]["source-checks"]["steps"][0]["name"] = "Checkout code"
        self.assertTrue(any("Chinese display name" in err for err in guard.validate(english)))


if __name__ == "__main__":
    unittest.main()
