import importlib.util
import io
import json
import os
import subprocess
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest import mock

WORKER_PATH = Path(__file__).with_name("claude_experiment_worker.py")
SPEC = importlib.util.spec_from_file_location("claude_experiment_worker", WORKER_PATH)
worker = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(worker)


def job(**overrides):
    value = {
        "id": "job-1",
        "flow_id": "flow-1",
        "node_id": "node-1",
        "agent_spec_id": "agent-1",
        "runtime": "claude-code",
        "model": "claude-sonnet-5-5",
        "prompt_ref": "",
        "policy": {
            "sandbox": "read-only",
            "network": "none",
            "tools": [],
            "max_turns": 1,
            "wall_seconds": 60,
            "max_children": 0,
            "max_depth": 0,
        },
    }
    value.update(overrides)
    return value


def envelope(**overrides):
    value = {
        "type": "result",
        "is_error": False,
        "num_turns": 1,
        "structured_output": {"output": "done"},
        "result": "done",
        "modelUsage": {"claude-sonnet-5-5": {}},
    }
    value.update(overrides)
    return value


def read_sidecar(path):
    fields = {}
    for line in Path(path).read_text(encoding="utf-8").splitlines():
        if not line:
            continue
        key, value = line.split("=", 1)
        fields[key] = value
    return fields


class CommandTests(unittest.TestCase):
    def test_build_command_is_hardened_and_explicit(self):
        command = worker.build_command(job())
        self.assertEqual("claude", command[0])
        self.assertIn("--model", command)
        self.assertEqual("claude-sonnet-5-5", command[command.index("--model") + 1])
        self.assertIn("--safe-mode", command)
        self.assertNotIn("--restricted", command)
        self.assertIn("--max-turns", command)
        self.assertEqual("1", command[command.index("--max-turns") + 1])
        self.assertIn("--strict-mcp-config", command)
        self.assertIn("--disable-slash-commands", command)
        self.assertIn("--permission-prompts", command)
        self.assertEqual("none", command[command.index("--permission-prompts") + 1])
        self.assertIn("--no-session-persistence", command)
        self.assertIn("--tools", command)
        self.assertEqual("", command[command.index("--tools") + 1])
        self.assertNotIn("--allowedTools", command)
        self.assertNotIn("--fallback-model", command)
        self.assertNotIn("--max-budget-usd", command)

    def test_policy_rejects_tools_invalid_turns_and_missing_limits(self):
        bad_cases = [
            job(policy={"tools": ["Read"], "max_turns": 1, "wall_seconds": 60}),
            job(policy={"tools": [], "max_turns": 0, "wall_seconds": 60}),
            job(policy={"tools": [], "max_turns": 1, "wall_seconds": 0}),
            job(model=""),
        ]
        for bad in bad_cases:
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    worker.build_command(bad)
        command = worker.build_command(
            job(policy={"tools": [], "max_turns": 2, "wall_seconds": 60}))
        self.assertEqual("2", command[command.index("--max-turns") + 1])

    def test_build_command_uses_configured_binary(self):
        with mock.patch.dict(os.environ, {"CAPSULE_CLAUDE_BIN": "/opt/claude"}):
            self.assertEqual("/opt/claude", worker.build_command(job())[0])


class PromptTests(unittest.TestCase):
    def test_reads_file_uri(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "prompt.md"
            path.write_text("do the work", encoding="utf-8")
            self.assertEqual(
                "do the work",
                worker.read_prompt(job(prompt_ref=path.as_uri())),
            )

    def test_reads_local_path(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "prompt.md"
            path.write_text("local prompt", encoding="utf-8")
            self.assertEqual(
                "local prompt", worker.read_prompt(job(prompt_ref=str(path)))
            )

    def test_rejects_remote_prompt_ref(self):
        with self.assertRaises(ValueError):
            worker.read_prompt(job(prompt_ref="s3://bucket/prompt.md"))

    def test_falls_back_to_job_json(self):
        prompt = worker.read_prompt(job(prompt_ref=""))
        self.assertIn("job-1", prompt)
        self.assertIn("Execute this job", prompt)


class OutputTests(unittest.TestCase):
    def test_extracts_structured_dict(self):
        self.assertEqual(
            {"output": "x"},
            worker.extract_output(envelope(structured_output={"output": "x"})),
        )

    def test_extracts_structured_json_string(self):
        self.assertEqual(
            {"output": "x"},
            worker.extract_output(envelope(structured_output='{"output":"x"}')),
        )

    def test_extracts_result_json(self):
        self.assertEqual(
            {"output": "x"},
            worker.extract_output(
                envelope(structured_output=None, result='{"output":"x"}')
            ),
        )

    def test_extracts_result_text(self):
        self.assertEqual(
            {"output": "plain"},
            worker.extract_output(envelope(structured_output=None, result="plain")),
        )

    def test_missing_output_raises(self):
        with self.assertRaises(ValueError):
            worker.extract_output(envelope(structured_output=None, result=None))

    def test_validate_output_rejects_extra_fields(self):
        with self.assertRaises(ValueError):
            worker.validate_output({
                "output": "x",
                "usage": {"total": 999999},
            })
        self.assertEqual({"output": "x", "summary": "s"},
                         worker.validate_output({"output": "x", "summary": "s"}))


class MeteringExtractionTests(unittest.TestCase):
    def test_extracts_tokens_without_double_counting_cache(self):
        meter = worker.extract_metering(envelope(
            usage={
                "input_tokens": 120,
                "output_tokens": 80,
                "cache_creation_input_tokens": 10,
                "cache_read_input_tokens": 20,
            },
            duration_ms=15,
            duration_api_ms=12,
            total_cost_usd=0.0123,
            modelUsage={"claude-sonnet-5-5": {}},
        ), "claude-sonnet-5-5")
        self.assertEqual("measured", meter["measure"])
        self.assertTrue(meter["has_total"])
        self.assertEqual(200, meter["total"])
        self.assertEqual(120, meter["details"]["input_tokens"])
        self.assertEqual(80, meter["details"]["output_tokens"])
        self.assertEqual(10, meter["details"]["cache_creation_input_tokens"])
        self.assertEqual(20, meter["details"]["cache_read_input_tokens"])
        self.assertEqual(1, meter["details"]["num_turns"])
        self.assertEqual(12300, meter["details"]["cli_reported_cost_usd_micros"])
        self.assertEqual("claude-sonnet-5-5", meter["model"])

    def test_missing_or_invalid_usage_is_unknown(self):
        self.assertEqual("unknown", worker.extract_metering(envelope(), "m")["measure"])
        self.assertEqual(
            "unknown",
            worker.extract_metering(
                envelope(usage={"input_tokens": -5, "output_tokens": 2}), "m"
            )["measure"],
        )
        self.assertEqual(
            "unknown",
            worker.extract_metering(
                envelope(usage={"input_tokens": True, "output_tokens": 2}), "m"
            )["measure"],
        )

    def test_multiple_models_flagged(self):
        meter = worker.extract_metering(envelope(
            usage={"input_tokens": 10, "output_tokens": 5},
            modelUsage={"model-a": {}, "model-b": {}},
        ), "model-a")
        self.assertIn("multiple_models_detected", meter["issues"])
        self.assertEqual(2, meter["details"]["model_count"])


class MainTests(unittest.TestCase):
    def run_main(self, payload, env=None):
        stdout = io.StringIO()
        stderr = io.StringIO()
        with mock.patch("sys.stdin", io.StringIO(json.dumps(payload))):
            with mock.patch.dict(os.environ, env or {}, clear=False):
                with redirect_stdout(stdout), redirect_stderr(stderr):
                    code = worker.main()
        return code, stdout.getvalue(), stderr.getvalue()

    def test_invalid_json_fails(self):
        stdout = io.StringIO()
        stderr = io.StringIO()
        with mock.patch("sys.stdin", io.StringIO("not-json")):
            with redirect_stdout(stdout), redirect_stderr(stderr):
                code = worker.main()
        self.assertEqual(1, code)
        self.assertIn("invalid job JSON", stderr.getvalue())

    def test_dry_run_does_not_invoke_claude(self):
        with mock.patch.object(worker.subprocess, "run") as run:
            code, stdout, stderr = self.run_main(
                job(), {"CAPSULE_CLAUDE_DRY_RUN": "1"}
            )
        self.assertEqual(0, code)
        self.assertEqual("", stderr)
        run.assert_not_called()
        self.assertTrue(json.loads(stdout)["dry_run"])
        self.assertEqual("job-1", json.loads(stdout)["job_id"])

    def test_hard_policy_rejection_does_not_invoke_claude(self):
        with tempfile.TemporaryDirectory() as directory:
            sidecar = Path(directory) / "usage.v1"
            with mock.patch.object(worker.subprocess, "run") as run:
                code, stdout, stderr = self.run_main(
                    job(policy={"tools": ["Read"], "max_turns": 1,
                                "wall_seconds": 60}),
                    {"CAPSULE_USAGE_PATH": str(sidecar),
                     "CAPSULE_ATTEMPT_ID": "attempt-1"},
                )
            self.assertEqual(1, code)
            self.assertEqual("", stdout)
            run.assert_not_called()
            self.assertIn("tools are disabled", stderr)
            self.assertFalse(sidecar.exists())

    def test_success_invokes_claude_isolated_and_keeps_business_output(self):
        completed = subprocess.CompletedProcess(
            ["claude"], 0, stdout=json.dumps(envelope()), stderr=""
        )
        seen = {}

        def fake_run(command, **kwargs):
            seen["command"] = command
            seen["cwd"] = kwargs["cwd"]
            seen["exists"] = os.path.isdir(kwargs["cwd"])
            seen["contents"] = os.listdir(kwargs["cwd"])
            seen["env_keys"] = set(kwargs["env"].keys())
            seen["timeout"] = kwargs["timeout"]
            seen["input"] = kwargs["input"]
            return completed

        with tempfile.TemporaryDirectory() as directory:
            prompt_path = Path(directory) / "prompt.md"
            prompt_path.write_text("prompt body", encoding="utf-8")
            sidecar_dir = Path(directory) / "usage"
            sidecar_dir.mkdir()
            sidecar = sidecar_dir / "usage.v1"
            with mock.patch.object(worker.subprocess, "run", side_effect=fake_run):
                code, stdout, stderr = self.run_main(
                    job(prompt_ref=prompt_path.as_uri()),
                    {"CAPSULE_CLAUDE_DRY_RUN": "0",
                     "CAPSULE_USAGE_PATH": str(sidecar),
                     "CAPSULE_ATTEMPT_ID": "attempt-1"},
                )
            self.assertEqual(0, code)
            self.assertEqual("", stderr)
            self.assertEqual({"output": "done"}, json.loads(stdout))
            self.assertTrue(seen["exists"])
            self.assertEqual([], seen["contents"])
            self.assertNotEqual(str(WORKER_PATH.parent), seen["cwd"])
            self.assertNotIn("CAPSULE_USAGE_PATH", seen["env_keys"])
            self.assertNotIn("CAPSULE_ATTEMPT_ID", seen["env_keys"])
            self.assertNotIn("CAPSULE_CLAUDE_DRY_RUN", seen["env_keys"])
            self.assertEqual(60, seen["timeout"])
            self.assertIn("--model", seen["command"])
            self.assertNotIn("--fallback-model", seen["command"])
            self.assertNotIn("--restricted", seen["command"])
            self.assertIn("--max-turns", seen["command"])
            self.assertEqual("1", seen["command"][seen["command"].index("--max-turns") + 1])
            self.assertEqual("", seen["command"][seen["command"].index("--tools") + 1])
            input_text = seen["input"].decode("utf-8") if isinstance(seen["input"], bytes) else seen["input"]
            self.assertIn("Execution policy", input_text)
            self.assertIn("prompt body", input_text)
            side = read_sidecar(sidecar)
            self.assertEqual("capsule-usage-v1", side["schema"])
            self.assertEqual("attempt-1", side["attempt_id"])
            self.assertEqual("claude-code-cli", side["source"])
            self.assertEqual("claude-sonnet-5-5", side["model"])
            self.assertEqual("tokens", side["unit"])
            self.assertEqual("unknown", side["measure"])
            self.assertNotIn("total", side)

    def test_success_sidecar_usage_and_failure_usage(self):
        with tempfile.TemporaryDirectory() as directory:
            sidecar = Path(directory) / "usage.v1"
            envelope_ok = envelope(
                usage={"input_tokens": 120, "output_tokens": 80,
                       "cache_creation_input_tokens": 10,
                       "cache_read_input_tokens": 20},
                duration_ms=15, duration_api_ms=12,
                modelUsage={"claude-sonnet-5-5": {}},
            )
            completed = subprocess.CompletedProcess(
                ["claude"], 0, stdout=json.dumps(envelope_ok), stderr=""
            )
            with mock.patch.object(worker.subprocess, "run", return_value=completed):
                code, stdout, stderr = self.run_main(
                    job(), {"CAPSULE_CLAUDE_DRY_RUN": "0",
                           "CAPSULE_USAGE_PATH": str(sidecar),
                           "CAPSULE_ATTEMPT_ID": "attempt-1"},
                )
            self.assertEqual(0, code)
            self.assertEqual({"output": "done"}, json.loads(stdout))
            side = read_sidecar(sidecar)
            self.assertEqual("measured", side["measure"])
            self.assertEqual("200", side["total"])
            self.assertEqual("120", side["detail.input_tokens"])
            self.assertEqual("80", side["detail.output_tokens"])
            self.assertEqual("10", side["detail.cache_creation_input_tokens"])
            self.assertEqual("20", side["detail.cache_read_input_tokens"])
            self.assertEqual("1", side["detail.num_turns"])

            sidecar.unlink()
            envelope_bad = envelope(
                is_error=True, api_error_status=500,
                usage={"input_tokens": 30, "output_tokens": 20},
            )
            completed_bad = subprocess.CompletedProcess(
                ["claude"], 7, stdout=json.dumps(envelope_bad), stderr=""
            )
            with mock.patch.object(worker.subprocess, "run", return_value=completed_bad):
                code, stdout, stderr = self.run_main(
                    job(), {"CAPSULE_CLAUDE_DRY_RUN": "0",
                           "CAPSULE_USAGE_PATH": str(sidecar),
                           "CAPSULE_ATTEMPT_ID": "attempt-1"},
                )
            self.assertEqual(1, code)
            self.assertEqual("", stdout)
            self.assertIn("status 7", stderr)
            side = read_sidecar(sidecar)
            self.assertEqual("measured", side["measure"])
            self.assertEqual("50", side["total"])

    def test_missing_usage_is_unknown_not_invented(self):
        with tempfile.TemporaryDirectory() as directory:
            sidecar = Path(directory) / "usage.v1"
            completed = subprocess.CompletedProcess(
                ["claude"], 0, stdout=json.dumps(envelope()), stderr=""
            )
            with mock.patch.object(worker.subprocess, "run", return_value=completed):
                code, stdout, stderr = self.run_main(
                    job(), {"CAPSULE_CLAUDE_DRY_RUN": "0",
                           "CAPSULE_USAGE_PATH": str(sidecar),
                           "CAPSULE_ATTEMPT_ID": "attempt-1"},
                )
            self.assertEqual(0, code)
            self.assertEqual({"output": "done"}, json.loads(stdout))
            side = read_sidecar(sidecar)
            self.assertEqual("unknown", side["measure"])
            self.assertNotIn("total", side)

    def test_forged_usage_in_business_output_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            sidecar = Path(directory) / "usage.v1"
            forged = envelope(
                structured_output={"output": "done", "usage": {"total": 999999}}
            )
            completed = subprocess.CompletedProcess(
                ["claude"], 0, stdout=json.dumps(forged), stderr=""
            )
            with mock.patch.object(worker.subprocess, "run", return_value=completed):
                code, stdout, stderr = self.run_main(
                    job(), {"CAPSULE_CLAUDE_DRY_RUN": "0",
                           "CAPSULE_USAGE_PATH": str(sidecar),
                           "CAPSULE_ATTEMPT_ID": "attempt-1"},
                )
            self.assertEqual(1, code)
            self.assertEqual("", stdout)
            self.assertIn("unexpected fields", stderr)
            side = read_sidecar(sidecar)
            self.assertEqual("unknown", side["measure"])
            self.assertNotIn("999999", side.get("total", ""))

    def test_invalid_usage_fields_become_unknown_not_measured(self):
        with tempfile.TemporaryDirectory() as directory:
            sidecar = Path(directory) / "usage.v1"
            bad_usage = envelope(
                structured_output={"output": "done"},
                usage={"input_tokens": -10, "output_tokens": 5},
            )
            completed = subprocess.CompletedProcess(
                ["claude"], 0, stdout=json.dumps(bad_usage), stderr=""
            )
            with mock.patch.object(worker.subprocess, "run", return_value=completed):
                code, stdout, stderr = self.run_main(
                    job(), {"CAPSULE_CLAUDE_DRY_RUN": "0",
                           "CAPSULE_USAGE_PATH": str(sidecar),
                           "CAPSULE_ATTEMPT_ID": "attempt-1"},
                )
            self.assertEqual(0, code)
            side = read_sidecar(sidecar)
            self.assertEqual("unknown", side["measure"])
            self.assertNotIn("total", side)

    def test_multiple_models_and_turn_overflow_fail(self):
        with tempfile.TemporaryDirectory() as directory:
            sidecar = Path(directory) / "usage.v1"
            env = {"CAPSULE_CLAUDE_DRY_RUN": "0",
                   "CAPSULE_USAGE_PATH": str(sidecar),
                   "CAPSULE_ATTEMPT_ID": "attempt-1"}
            fallback = envelope(
                usage={"input_tokens": 10, "output_tokens": 5},
                modelUsage={"model-a": {}, "model-b": {}},
            )
            completed = subprocess.CompletedProcess(
                ["claude"], 0, stdout=json.dumps(fallback), stderr=""
            )
            with mock.patch.object(worker.subprocess, "run", return_value=completed):
                code, stdout, stderr = self.run_main(job(), env)
            self.assertEqual(1, code)
            self.assertIn("multiple models", stderr)
            side = read_sidecar(sidecar)
            self.assertEqual("measured", side["measure"])
            self.assertEqual("15", side["total"])
            self.assertEqual("2", side["detail.model_count"])

            sidecar.unlink()
            over = envelope(
                num_turns=2,
                usage={"input_tokens": 7, "output_tokens": 3},
            )
            completed = subprocess.CompletedProcess(
                ["claude"], 0, stdout=json.dumps(over), stderr=""
            )
            with mock.patch.object(worker.subprocess, "run", return_value=completed):
                code, stdout, stderr = self.run_main(job(), env)
            self.assertEqual(1, code)
            self.assertIn("hard turn limit", stderr)
            side = read_sidecar(sidecar)
            self.assertEqual("measured", side["measure"])
            self.assertEqual("10", side["total"])
            self.assertEqual("2", side["detail.num_turns"])

    def test_missing_output_token_is_partial_not_measured(self):
        with tempfile.TemporaryDirectory() as directory:
            sidecar = Path(directory) / "usage.v1"
            partial = envelope(
                usage={"input_tokens": 113,
                       "cache_creation_input_tokens": 3,
                       "cache_read_input_tokens": 31},
            )
            completed = subprocess.CompletedProcess(
                ["claude"], 0, stdout=json.dumps(partial), stderr=""
            )
            with mock.patch.object(worker.subprocess, "run", return_value=completed):
                code, stdout, stderr = self.run_main(
                    job(), {"CAPSULE_CLAUDE_DRY_RUN": "0",
                           "CAPSULE_USAGE_PATH": str(sidecar),
                           "CAPSULE_ATTEMPT_ID": "attempt-1"},
                )
            self.assertEqual(0, code)
            side = read_sidecar(sidecar)
            self.assertEqual("partial", side["measure"])
            self.assertEqual("113", side["total"])
            self.assertEqual("113", side["detail.input_tokens"])
            self.assertNotIn("detail.output_tokens", side)

    def test_duplicate_usage_keys_make_usage_unknown_business_preserved(self):
        raw = ('{"type":"result","is_error":false,"num_turns":1,'
               '"structured_output":{"output":"dup-ok"},'
               '"result":"dup-ok",'
               '"usage":{"input_tokens":113,"input_tokens":29,"output_tokens":17},'
               '"modelUsage":{"claude-sonnet-5-5":{}}}')
        with tempfile.TemporaryDirectory() as directory:
            sidecar = Path(directory) / "usage.v1"
            completed = subprocess.CompletedProcess(
                ["claude"], 0, stdout=raw, stderr=""
            )
            with mock.patch.object(worker.subprocess, "run", return_value=completed):
                code, stdout, stderr = self.run_main(
                    job(), {"CAPSULE_CLAUDE_DRY_RUN": "0",
                           "CAPSULE_USAGE_PATH": str(sidecar),
                           "CAPSULE_ATTEMPT_ID": "attempt-1"},
                )
            self.assertEqual(0, code)
            self.assertEqual({"output": "dup-ok"}, json.loads(stdout))
            side = read_sidecar(sidecar)
            self.assertEqual("unknown", side["measure"])
            self.assertNotIn("total", side)
            self.assertEqual("1", side["detail.metering_conflict"])

    def test_model_drift_fails_and_keeps_actual_source_usage(self):
        with tempfile.TemporaryDirectory() as directory:
            sidecar = Path(directory) / "usage.v1"
            drifted = envelope(
                usage={"input_tokens": 113, "output_tokens": 17},
                modelUsage={"substitute-snapshot": {}},
            )
            completed = subprocess.CompletedProcess(
                ["claude"], 0, stdout=json.dumps(drifted), stderr=""
            )
            with mock.patch.object(worker.subprocess, "run", return_value=completed):
                code, stdout, stderr = self.run_main(
                    job(), {"CAPSULE_CLAUDE_DRY_RUN": "0",
                           "CAPSULE_USAGE_PATH": str(sidecar),
                           "CAPSULE_ATTEMPT_ID": "attempt-1"},
                )
            self.assertEqual(1, code)
            self.assertEqual("", stdout)
            self.assertIn("model drift", stderr)
            side = read_sidecar(sidecar)
            self.assertEqual("substitute-snapshot", side["model"])
            self.assertEqual("measured", side["measure"])
            self.assertEqual("130", side["total"])

    def test_max_turns_positive_is_passed_and_checked_against_receipt(self):
        with tempfile.TemporaryDirectory() as directory:
            sidecar = Path(directory) / "usage.v1"
            two_turns = envelope(
                num_turns=2,
                usage={"input_tokens": 10, "output_tokens": 5},
            )
            completed = subprocess.CompletedProcess(
                ["claude"], 0, stdout=json.dumps(two_turns), stderr=""
            )
            policy = {"tools": [], "max_turns": 2, "wall_seconds": 60}
            with mock.patch.object(worker.subprocess, "run", return_value=completed) as run:
                code, stdout, stderr = self.run_main(
                    job(policy=policy),
                    {"CAPSULE_CLAUDE_DRY_RUN": "0",
                     "CAPSULE_USAGE_PATH": str(sidecar),
                     "CAPSULE_ATTEMPT_ID": "attempt-1"},
                )
            self.assertEqual(0, code, stderr)
            command = run.call_args.args[0]
            self.assertEqual("2", command[command.index("--max-turns") + 1])

    def test_empty_or_whitespace_model_key_is_unverified(self):
        for key in ("", "   ", "bad model"):
            with self.subTest(key=key):
                with mock.patch.object(
                    worker.subprocess, "run",
                    return_value=subprocess.CompletedProcess(
                        ["claude"], 0,
                        stdout=json.dumps(envelope(modelUsage={key: {}})),
                        stderr=""),
                ):
                    code, stdout, stderr = self.run_main(job())
                self.assertEqual(1, code)
                self.assertIn("modelUsage", stderr)

    def test_unverified_or_multi_model_sidecar_not_attributed_to_requested(self):
        cases = [
            ("empty_key", {"": {}}, "unverified"),
            ("missing", {}, "unverified"),
            ("multiple", {"model-a": {}, "model-b": {}}, "multiple-models"),
        ]
        for name, model_usage, expected_model in cases:
            with self.subTest(name=name):
                with tempfile.TemporaryDirectory() as directory:
                    sidecar = Path(directory) / "usage.v1"
                    envl = envelope(
                        usage={"input_tokens": 113, "output_tokens": 17},
                        modelUsage=model_usage,
                    )
                    completed = subprocess.CompletedProcess(
                        ["claude"], 0, stdout=json.dumps(envl), stderr=""
                    )
                    with mock.patch.object(worker.subprocess, "run", return_value=completed):
                        code, stdout, stderr = self.run_main(
                            job(), {"CAPSULE_CLAUDE_DRY_RUN": "0",
                                   "CAPSULE_USAGE_PATH": str(sidecar),
                                   "CAPSULE_ATTEMPT_ID": "attempt-1"},
                        )
                    self.assertEqual(1, code)
                    self.assertEqual("", stdout)
                    side = read_sidecar(sidecar)
                    self.assertEqual(expected_model, side["model"])
                    self.assertNotEqual("claude-sonnet-5-5", side["model"])
                    self.assertEqual("measured", side["measure"])
                    self.assertEqual("130", side["total"])

    def test_usage_alias_conflict_becomes_unknown_not_measured_130(self):
        with tempfile.TemporaryDirectory() as directory:
            sidecar = Path(directory) / "usage.v1"
            conflict = envelope(usage={
                "input_tokens": 113, "inputTokens": 81,
                "output_tokens": 17,
            })
            completed = subprocess.CompletedProcess(
                ["claude"], 0, stdout=json.dumps(conflict), stderr=""
            )
            with mock.patch.object(worker.subprocess, "run", return_value=completed):
                code, stdout, stderr = self.run_main(
                    job(), {"CAPSULE_CLAUDE_DRY_RUN": "0",
                           "CAPSULE_USAGE_PATH": str(sidecar),
                           "CAPSULE_ATTEMPT_ID": "attempt-1"},
                )
            self.assertEqual(0, code, stderr)
            self.assertEqual({"output": "done"}, json.loads(stdout))
            side = read_sidecar(sidecar)
            self.assertEqual("unknown", side["measure"])
            self.assertNotIn("total", side)
            self.assertEqual("1", side["detail.metering_conflict"])

    def test_invalid_utf8_stdout_fails_cleanly_with_unknown_usage(self):
        with tempfile.TemporaryDirectory() as directory:
            sidecar = Path(directory) / "usage.v1"
            completed = subprocess.CompletedProcess(
                ["claude"], 1, stdout=b"\xff\xfe\x00bad", stderr=b"secret-path"
            )
            with mock.patch.object(worker.subprocess, "run", return_value=completed):
                code, stdout, stderr = self.run_main(
                    job(), {"CAPSULE_CLAUDE_DRY_RUN": "0",
                           "CAPSULE_USAGE_PATH": str(sidecar),
                           "CAPSULE_ATTEMPT_ID": "attempt-1"},
                )
            self.assertEqual(1, code)
            self.assertEqual("", stdout)
            self.assertNotIn("Traceback", stderr)
            self.assertNotIn("secret-path", stderr)
            self.assertIn("status 1", stderr)
            side = read_sidecar(sidecar)
            self.assertEqual("unknown", side["measure"])
            self.assertNotIn("total", side)

    def test_missing_model_usage_is_unverified(self):
        with mock.patch.object(
            worker.subprocess, "run",
            return_value=subprocess.CompletedProcess(
                ["claude"], 0,
                stdout=json.dumps(envelope(modelUsage={})), stderr=""),
        ):
            code, stdout, stderr = self.run_main(job())
        self.assertEqual(1, code)
        self.assertIn("modelUsage", stderr)

    def test_nonzero_exit_fails_without_leaking_stderr(self):
        completed = subprocess.CompletedProcess(
            ["claude"], 7, stdout="", stderr="secret-ish diagnostic"
        )
        with mock.patch.object(worker.subprocess, "run", return_value=completed):
            code, stdout, stderr = self.run_main(job())
        self.assertEqual(1, code)
        self.assertEqual("", stdout)
        self.assertIn("status 7", stderr)
        self.assertNotIn("secret-ish", stderr)

    def test_timeout_fails_and_writes_unknown_sidecar(self):
        with tempfile.TemporaryDirectory() as directory:
            sidecar = Path(directory) / "usage.v1"
            with mock.patch.object(
                worker.subprocess, "run",
                side_effect=subprocess.TimeoutExpired("claude", 60),
            ):
                code, stdout, stderr = self.run_main(
                    job(), {"CAPSULE_CLAUDE_DRY_RUN": "0",
                           "CAPSULE_USAGE_PATH": str(sidecar),
                           "CAPSULE_ATTEMPT_ID": "attempt-1"},
                )
            self.assertEqual(1, code)
            self.assertIn("timed out", stderr)
            side = read_sidecar(sidecar)
            self.assertEqual("unknown", side["measure"])
            self.assertNotIn("total", side)

    def test_missing_binary_fails(self):
        with mock.patch.object(
            worker.subprocess, "run", side_effect=FileNotFoundError()
        ):
            code, stdout, stderr = self.run_main(job())
        self.assertEqual(1, code)
        self.assertIn("not found", stderr)

    def test_error_envelope_fails(self):
        completed = subprocess.CompletedProcess(
            ["claude"], 0, stdout=json.dumps(envelope(is_error=True)), stderr=""
        )
        with mock.patch.object(worker.subprocess, "run", return_value=completed):
            code, stdout, stderr = self.run_main(job())
        self.assertEqual(1, code)
        self.assertIn("reported an error", stderr)

    def test_invalid_output_fails(self):
        completed = subprocess.CompletedProcess(
            ["claude"], 0, stdout="not-json", stderr=""
        )
        with mock.patch.object(worker.subprocess, "run", return_value=completed):
            code, stdout, stderr = self.run_main(job())
        self.assertEqual(1, code)
        self.assertIn("not JSON", stderr)


if __name__ == "__main__":
    unittest.main()
