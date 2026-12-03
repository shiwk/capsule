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

WORKER_PATH = Path(__file__).with_name("claude_worker.py")
SPEC = importlib.util.spec_from_file_location("claude_worker", WORKER_PATH)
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
            "sandbox": "workspace-write",
            "network": "none",
            "tools": ["Read", "Write"],
            "max_turns": 8,
            "wall_seconds": 60,
            "max_children": 0,
            "max_depth": 0,
        },
    }
    value.update(overrides)
    return value


def envelope(**overrides):
    value = {
        "is_error": False,
        "structured_output": {"output": "done"},
        "result": "done",
    }
    value.update(overrides)
    return value


class CommandTests(unittest.TestCase):
    def test_build_command_includes_policy_and_model(self):
        command = worker.build_command(job())
        self.assertEqual("claude", command[0])
        self.assertIn("--model", command)
        self.assertEqual("claude-sonnet-5-5", command[command.index("--model") + 1])
        self.assertEqual("Read,Write", command[command.index("--tools") + 1])
        self.assertEqual("Read,Write", command[command.index("--allowedTools") + 1])
        self.assertIn("--safe-mode", command)
        self.assertIn("--permission-prompts", command)
        self.assertEqual("none", command[command.index("--permission-prompts") + 1])

    def test_build_command_disables_tools_when_policy_has_none(self):
        command = worker.build_command(job(policy={"tools": []}))
        self.assertEqual("", command[command.index("--tools") + 1])
        self.assertNotIn("--allowedTools", command)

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
        self.assertIn("Execute this Takt job", prompt)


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

    def test_success_invokes_claude_and_prints_output(self):
        completed = subprocess.CompletedProcess(
            ["claude"], 0, stdout=json.dumps(envelope()), stderr=""
        )
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "prompt.md"
            path.write_text("prompt body", encoding="utf-8")
            with mock.patch.object(
                worker.subprocess, "run", return_value=completed
            ) as run:
                code, stdout, stderr = self.run_main(
                    job(prompt_ref=path.as_uri()), {"CAPSULE_CLAUDE_DRY_RUN": "0"}
                )
        self.assertEqual(0, code)
        self.assertEqual("", stderr)
        self.assertEqual({"output": "done"}, json.loads(stdout))
        args, kwargs = run.call_args
        self.assertIn("--model", args[0])
        self.assertIn("Execution policy", kwargs["input"])
        self.assertIn("prompt body", kwargs["input"])
        self.assertEqual(60, kwargs["timeout"])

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

    def test_timeout_fails(self):
        with mock.patch.object(
            worker.subprocess, "run", side_effect=subprocess.TimeoutExpired("claude", 60)
        ):
            code, stdout, stderr = self.run_main(job())
        self.assertEqual(1, code)
        self.assertIn("timed out", stderr)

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