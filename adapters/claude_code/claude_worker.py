#!/usr/bin/env python3
"""Claude Code harness worker for Capsule/Takt.

stdin  : Takt job JSON
stdout : agent output JSON
stderr : bounded error description

This worker is launched by Capsule's ProcessAgentRuntime.  It deliberately
does not read credentials; Claude Code uses its existing login/token plan.
Set CAPSULE_CLAUDE_DRY_RUN=1 to exercise the protocol without a model call.
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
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
    "required": ["output"],
    "additionalProperties": False,
}


def fail(message: str) -> int:
    print(f"claude worker: {message}", file=sys.stderr)
    return 1


def read_prompt(job: dict[str, Any]) -> str:
    prompt_ref = str(job.get("prompt_ref") or "")
    if prompt_ref:
        parsed = urllib.parse.urlparse(prompt_ref)
        if parsed.scheme == "file":
            path = Path(urllib.parse.unquote(parsed.path))
            return path.read_text(encoding="utf-8")
        if parsed.scheme in ("artifact", "s3", "http", "https"):
            raise ValueError(f"prompt_ref requires a local file URI: {prompt_ref}")
        path = Path(prompt_ref)
        if path.is_file():
            return path.read_text(encoding="utf-8")

    # Takt jobs normally carry a prompt_ref.  Keep a deterministic fallback so
    # a manually submitted job still produces a useful, bounded prompt.
    return (
        "Execute this Takt job.\n\n"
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


def build_command(job: dict[str, Any]) -> list[str]:
    policy = job.get("policy") or {}
    tools = [str(tool) for tool in policy.get("tools", [])]
    command = [
        os.environ.get("CAPSULE_CLAUDE_BIN", "claude"),
        "-p",
        "--output-format",
        "json",
        "--json-schema",
        json.dumps(OUTPUT_SCHEMA, separators=(",", ":")),
        "--safe-mode",
        "--strict-mcp-config",
        "--disable-slash-commands",
        "--permission-prompts",
        "none",
        "--no-session-persistence",
    ]
    if tools:
        joined = ",".join(tools)
        command.extend(["--tools", joined, "--allowedTools", joined])
    else:
        command.extend(["--tools", ""])

    model = str(job.get("model") or "")
    if model:
        command.extend(["--model", model])
    return command


def extract_output(envelope: dict[str, Any]) -> dict[str, Any]:
    structured = envelope.get("structured_output")
    if isinstance(structured, dict):
        return structured
    if isinstance(structured, str):
        try:
            return json.loads(structured)
        except json.JSONDecodeError:
            return {"output": structured}

    result = envelope.get("result")
    if isinstance(result, str):
        try:
            return json.loads(result)
        except json.JSONDecodeError:
            return {"output": result}
    raise ValueError("Claude Code returned no structured output")


def main() -> int:
    raw = sys.stdin.read()
    try:
        job = json.loads(raw)
    except json.JSONDecodeError as error:
        return fail(f"invalid job JSON: {error}")
    if not isinstance(job, dict):
        return fail("job JSON must be an object")

    if os.environ.get("CAPSULE_CLAUDE_DRY_RUN") == "1":
        print(
            json.dumps(
                {
                    "output": "capsule claude dry run",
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
    command = build_command(job)
    body = policy_text(job) + "\n\nTask:\n" + prompt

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
        return fail("claude executable was not found")
    except subprocess.TimeoutExpired:
        return fail(f"claude timed out after {timeout}s")

    if completed.returncode != 0:
        # Do not forward raw stderr: it may contain request or environment
        # details.  The controller only needs a bounded failure reason.
        return fail(f"claude exited with status {completed.returncode}")

    try:
        envelope = json.loads(completed.stdout)
    except json.JSONDecodeError as error:
        return fail(f"claude output is not JSON: {error}")
    if not isinstance(envelope, dict):
        return fail("claude output must be a JSON object")
    if envelope.get("is_error"):
        return fail(f"claude reported an error (status={envelope.get('api_error_status')})")

    try:
        output = extract_output(envelope)
    except ValueError as error:
        return fail(str(error))

    print(json.dumps(output, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())