#!/usr/bin/env python3
"""Codex harness worker for Capsule.

stdin  : job JSON
stdout : agent output JSON

The worker launches `codex exec` in a bounded, non-interactive mode. It uses the
operator's existing Codex login and never reads or prints credentials.
Set CAPSULE_CODEX_DRY_RUN=1 to exercise the protocol without a model call.
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import urllib.parse
from pathlib import Path
from typing import Any

OUTPUT_SCHEMA = {
    "type": "object",
    "properties": {
        "output": {"type": "string"},
        "summary": {"type": "string"},
        "artifacts": {"type": "array", "items": {"type": "string"}},
    },
    "required": ["output", "summary", "artifacts"],
    "additionalProperties": False,
}

SANDBOX_MODES = {"read-only", "workspace-write", "danger-full-access"}


def fail(message: str) -> int:
    print(f"codex worker: {message}", file=sys.stderr)
    return 1


def read_prompt(job: dict[str, Any]) -> str:
    prompt_ref = str(job.get("prompt_ref") or "")
    if prompt_ref:
        parsed = urllib.parse.urlparse(prompt_ref)
        if parsed.scheme == "file":
            return Path(urllib.parse.unquote(parsed.path)).read_text(encoding="utf-8")
        if parsed.scheme in ("artifact", "s3", "http", "https"):
            raise ValueError(f"prompt_ref requires a local file URI: {prompt_ref}")
        path = Path(prompt_ref)
        if path.is_file():
            return path.read_text(encoding="utf-8")

    return (
        "Execute this job.\n\n"
        + json.dumps(job, ensure_ascii=False, indent=2)
        + "\n\nReturn the structured output described by the JSON schema."
    )


def policy_text(job: dict[str, Any]) -> str:
    policy = job.get("policy") or {}
    return (
        "Execution policy:\n"
        f"- sandbox: {policy.get('sandbox', '')}\n"
        f"- network: {policy.get('network', '')}\n"
        f"- tools: {', '.join(policy.get('tools', []))}\n"
        f"- max_turns: {policy.get('max_turns', 0)}\n"
        f"- wall_seconds: {policy.get('wall_seconds', 0)}\n"
        f"- max_children: {policy.get('max_children', 0)}\n"
        f"- max_depth: {policy.get('max_depth', 0)}\n"
    )


def sandbox_mode(job: dict[str, Any]) -> str:
    value = str((job.get("policy") or {}).get("sandbox") or "workspace-write")
    return value if value in SANDBOX_MODES else "workspace-write"


def build_command(
    job: dict[str, Any], schema_path: Path, output_path: Path
) -> list[str]:
    command = [
        os.environ.get("CAPSULE_CODEX_BIN", "codex"),
        "-a",
        "never",
        "exec",
        "--skip-git-repo-check",
        "--ephemeral",
        "--ignore-user-config",
        "--ignore-rules",
        "--sandbox",
        sandbox_mode(job),
        "--color",
        "never",
        "--output-schema",
        str(schema_path),
        "--output-last-message",
        str(output_path),
    ]

    model = str(job.get("model") or "")
    if model:
        command.extend(["--model", model])

    cwd = os.environ.get("CAPSULE_CODEX_CWD", "")
    if cwd:
        command.extend(["--cd", cwd])

    command.append("-")
    return command


def parse_output(text: str) -> dict[str, Any]:
    try:
        value = json.loads(text)
    except json.JSONDecodeError:
        return {"output": text.strip()}
    if not isinstance(value, dict):
        raise ValueError("Codex output must be a JSON object")
    return value


def main() -> int:
    raw = sys.stdin.read()
    try:
        job = json.loads(raw)
    except json.JSONDecodeError as error:
        return fail(f"invalid job JSON: {error}")
    if not isinstance(job, dict):
        return fail("job JSON must be an object")

    if os.environ.get("CAPSULE_CODEX_DRY_RUN") == "1":
        print(
            json.dumps(
                {
                    "output": "capsule codex dry run",
                    "summary": "no model call was made",
                    "dry_run": True,
                    "job_id": job.get("id", ""),
                    "prompt_ref": job.get("prompt_ref", ""),
                    "policy": job.get("policy", {}),
                },
                ensure_ascii=False,
            )
        )
        return 0

    try:
        prompt = read_prompt(job)
    except (OSError, ValueError) as error:
        return fail(f"cannot read prompt: {error}")

    policy = job.get("policy") or {}
    wall_seconds = int(policy.get("wall_seconds") or 0)
    timeout = wall_seconds if wall_seconds > 0 else 300
    body = policy_text(job) + "\n\nTask:\n" + prompt

    with tempfile.TemporaryDirectory(prefix="capsule-codex-") as directory:
        root = Path(directory)
        schema_path = root / "schema.json"
        output_path = root / "last-message.json"
        schema_path.write_text(json.dumps(OUTPUT_SCHEMA), encoding="utf-8")
        command = build_command(job, schema_path, output_path)

        try:
            completed = subprocess.run(
                command,
                input=body,
                text=True,
                capture_output=True,
                timeout=timeout,
                check=False,
            )
        except FileNotFoundError:
            return fail("codex executable was not found")
        except subprocess.TimeoutExpired:
            return fail(f"codex timed out after {timeout}s")

        if completed.returncode != 0:
            # Do not forward raw stderr: it may contain request or environment
            # details. The controller only needs a bounded failure reason.
            return fail(f"codex exited with status {completed.returncode}")

        if not output_path.is_file():
            return fail("codex produced no last message")
        text = output_path.read_text(encoding="utf-8").strip()
        if not text:
            return fail("codex last message is empty")

    try:
        output = parse_output(text)
    except ValueError as error:
        return fail(str(error))

    print(json.dumps(output, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())