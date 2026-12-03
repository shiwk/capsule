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

WORKER_PATH = Path(__file__).with_name("codex_worker.py")
SPEC = importlib.util.spec_from_file_location("codex_worker", WORKER_PATH)
worker = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(worker)


def job(**overrides):
    value = {
        "id": "job-1",
        "flow_id": "flow-1",
        "node_id": "node-1",
        "agent_spec_id": "agent-1",
        "runtime": "codex",
        "model": "gpt-5-codex",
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


def command_output_path(command):
    return Path(command[command.index("--output-last-message") + 1])


class CommandTests(unittest.TestCase):
    def test_build_command_includes_exec_policy_and_model(self):
        command = worker.build_command(
            job(), Path("/tmp/schema.json"), Path("/tmp/last.json")
        )
        self.assertEqual("codex", command[0])
        self.assertEqual(["-a", "never", "exec"], command[1:4])
        self.assertIn("--skip-git-repo-check", command)
        self.assertIn("--ephemeral", command)
        self.assertIn("--ignore-user-config", command)
        self.assertIn("--ignore-rules", command)
        self.assertEqual("workspace-write", command[command.index("--sandbox") + 1])
        self.assertEqual("gpt-5-codex", command[command.index("--model") + 1])
        self.assertEqual("/tmp/schema.json", command[command.index("--output-schema") + 1])
        self.assertEqual("/tmp/last.json", command[command.index("--output-last-message") + 1])
        self.assertEqual("-", command[-1])

    def test_invalid_sandbox_falls_back_to_workspace_write(self):
        command = worker.build_command(
            job(policy={"sandbox": "unknown"}),
            Path("/tmp/schema.json"),
            Path("/tmp/last.json"),
        )
        self.assertEqual("workspace-write", command[command.index("--sandbox") + 1])

    def test_build_command_uses_configured_binary_and_cwd(self):
        with mock.patch.dict(
            os.environ, {"CAPSULE_CODEX_BIN": "/opt/codex", "CAPSULE_CODEX_CWD": "/work"}
        ):
            command = worker.build_command(
                job(), Path("/tmp/schema.json"), Path("/tmp/last.json")
            )
        self.assertEqual("/opt/codex", command[0])
        self.assertEqual("/work", command[command.index("--cd") + 1])

    def test_build_command_omits_model_when_empty(self):
        command = worker.build_command(
            job(model=""), Path("/tmp/schema.json"), Path("/tmp/last.json")
        )
        self.assertNotIn("--model", command)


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
            worker.read_prompt(job(prompt_ref="https://example.com/prompt.md"))

    def test_falls_back_to_job_json(self):
        prompt = worker.read_prompt(job(prompt_ref=""))
        self.assertIn("job-1", prompt)
        self.assertIn("Execute this job", prompt)


class OutputTests(unittest.TestCase):
    def test_schema_requires_every_property(self):
        properties = set(worker.OUTPUT_SCHEMA["properties"])
        required = set(worker.OUTPUT_SCHEMA["required"])
        self.assertEqual(properties, required)

    def test_parses_json_object(self):
        self.assertEqual(
            {"output": "done"}, worker.parse_output('{"output":"done"}')
        )

    def test_parses_plain_text(self):
        self.assertEqual({"output": "plain"}, worker.parse_output("plain"))

    def test_rejects_non_object_json(self):
        with self.assertRaises(ValueError):
            worker.parse_output("[1,2,3]")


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

    def test_dry_run_does_not_invoke_codex(self):
        with mock.patch.object(worker.subprocess, "run") as run:
            code, stdout, stderr = self.run_main(
                job(), {"CAPSULE_CODEX_DRY_RUN": "1"}
            )
        self.assertEqual(0, code)
        self.assertEqual("", stderr)
        run.assert_not_called()
        self.assertTrue(json.loads(stdout)["dry_run"])

    def test_success_invokes_codex_and_prints_output(self):
        def fake_run(command, **kwargs):
            command_output_path(command).write_text(
                json.dumps({"output": "done"}), encoding="utf-8"
            )
            return subprocess.CompletedProcess(command, 0, stdout="", stderr="")

        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "prompt.md"
            path.write_text("prompt body", encoding="utf-8")
            with mock.patch.object(worker.subprocess, "run", side_effect=fake_run) as run:
                code, stdout, stderr = self.run_main(
                    job(prompt_ref=path.as_uri()), {"CAPSULE_CODEX_DRY_RUN": "0"}
                )

        self.assertEqual(0, code)
        self.assertEqual("", stderr)
        self.assertEqual({"output": "done"}, json.loads(stdout))
        args, kwargs = run.call_args
        self.assertIn("--sandbox", args[0])
        self.assertIn("Execution policy", kwargs["input"])
        self.assertIn("prompt body", kwargs["input"])
        self.assertEqual(60, kwargs["timeout"])

    def test_nonzero_exit_fails_without_leaking_stderr(self):
        completed = subprocess.CompletedProcess(
            ["codex"], 9, stdout="", stderr="secret-ish diagnostic"
        )
        with mock.patch.object(worker.subprocess, "run", return_value=completed):
            code, stdout, stderr = self.run_main(job())
        self.assertEqual(1, code)
        self.assertEqual("", stdout)
        self.assertIn("status 9", stderr)
        self.assertNotIn("secret-ish", stderr)

    def test_timeout_fails(self):
        with mock.patch.object(
            worker.subprocess, "run", side_effect=subprocess.TimeoutExpired("codex", 60)
        ):
            code, _, stderr = self.run_main(job())
        self.assertEqual(1, code)
        self.assertIn("timed out", stderr)

    def test_missing_binary_fails(self):
        with mock.patch.object(worker.subprocess, "run", side_effect=FileNotFoundError()):
            code, _, stderr = self.run_main(job())
        self.assertEqual(1, code)
        self.assertIn("not found", stderr)

    def test_missing_last_message_fails(self):
        completed = subprocess.CompletedProcess(["codex"], 0, stdout="", stderr="")
        with mock.patch.object(worker.subprocess, "run", return_value=completed):
            code, _, stderr = self.run_main(job())
        self.assertEqual(1, code)
        self.assertIn("no last message", stderr)

    def test_empty_last_message_fails(self):
        def fake_run(command, **kwargs):
            command_output_path(command).write_text("", encoding="utf-8")
            return subprocess.CompletedProcess(command, 0, stdout="", stderr="")

        with mock.patch.object(worker.subprocess, "run", side_effect=fake_run):
            code, _, stderr = self.run_main(job())
        self.assertEqual(1, code)
        self.assertIn("empty", stderr)


if __name__ == "__main__":
    unittest.main()