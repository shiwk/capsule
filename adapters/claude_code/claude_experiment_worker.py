#!/usr/bin/env python3
"""Claude Code harness worker for Capsule.

stdin  : job JSON
stdout : agent output JSON
stderr : bounded error description

This worker is launched by Capsule's ProcessAgentRuntime.  It deliberately
does not read credentials; Claude Code uses its existing login/token plan.
Set CAPSULE_CLAUDE_DRY_RUN=1 to exercise the protocol without a model call.

R8 execution profile:
- explicit fixed model (job.model), no fallback-model argument;
- no tools (non-empty policy.tools is rejected);
- positive max_turns passed to the CLI as --max-turns and checked against the
  returned num_turns; zero/missing turn limits are rejected;
- positive wall_seconds hard timeout, enforced on the CLI subprocess;
- --safe-mode preserves the operator's existing token-plan route while
  disabling project/skill/MCP customizations; --restricted is not used;
- isolated empty task working directory and restricted/safe CLI mode;
- trusted outer metering via a versioned sidecar at CAPSULE_USAGE_PATH, bound
  to CAPSULE_ATTEMPT_ID.  Business output on stdout never supplies usage.
"""

from __future__ import annotations

import json
import math
import os
import subprocess
import sys
import tempfile
import time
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
OUTPUT_KEYS = {"output", "summary", "artifacts"}
MAX_METER_VALUE = 1_000_000_000_000_000


def fail(message: str) -> int:
    print(f"claude worker: {message}", file=sys.stderr)
    return 1


def safe_text(value: str, limit: int = 256) -> bool:
    if not isinstance(value, str) or not value or len(value) > limit:
        return False
    return all(ord(ch) >= 0x20 and ord(ch) != 0x7F for ch in value)


def valid_model_key(value: Any) -> bool:
    if not isinstance(value, str) or not value or len(value) > 256:
        return False
    if value != value.strip():
        return False
    return all(0x21 <= ord(ch) <= 0x7E for ch in value)


def validate_job(job: dict[str, Any]) -> tuple[str, dict[str, Any], int, int]:
    if not isinstance(job, dict):
        raise ValueError("job JSON must be an object")
    model = job.get("model")
    if not valid_model_key(model):
        raise ValueError("explicit valid model is required")
    policy = job.get("policy")
    if not isinstance(policy, dict):
        raise ValueError("policy is required")
    tools = policy.get("tools", [])
    if tools is None:
        tools = []
    if not isinstance(tools, list) or tools:
        raise ValueError("tools are disabled by this adapter; policy.tools must be empty")
    max_turns = policy.get("max_turns")
    if isinstance(max_turns, bool) or not isinstance(max_turns, int) or max_turns <= 0:
        raise ValueError("positive max_turns hard limit is required")
    wall_seconds = policy.get("wall_seconds")
    if isinstance(wall_seconds, bool) or not isinstance(wall_seconds, int) or wall_seconds <= 0:
        raise ValueError("positive wall_seconds hard limit is required")
    return model, policy, wall_seconds, max_turns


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

    # Jobs normally carry a prompt_ref.  Keep a deterministic fallback so a
    # manually submitted job still produces a useful, bounded prompt.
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
        "- tools: none (disabled by adapter)\n"
        f"- max_turns: {policy.get('max_turns', 0)}\n"
        f"- wall_seconds: {policy.get('wall_seconds', 0)}\n"
        f"- max_children: {policy.get('max_children', 0)}\n"
        f"- max_depth: {policy.get('max_depth', 0)}\n"
    )


def build_command(job: dict[str, Any]) -> list[str]:
    model, _, _, max_turns = validate_job(job)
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
        "--tools",
        "",
        "--max-turns",
        str(max_turns),
        "--model",
        model,
    ]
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


def validate_output(output: Any) -> dict[str, Any]:
    if not isinstance(output, dict):
        raise ValueError("structured output must be a JSON object")
    if not isinstance(output.get("output"), str):
        raise ValueError("structured output requires string field 'output'")
    extra = set(output.keys()) - OUTPUT_KEYS
    if extra:
        raise ValueError("structured output contains unexpected fields")
    if "summary" in output and not isinstance(output["summary"], str):
        raise ValueError("structured output summary must be a string")
    if "artifacts" in output:
        artifacts = output["artifacts"]
        if not isinstance(artifacts, list) or not all(isinstance(x, str) for x in artifacts):
            raise ValueError("structured output artifacts must be a list of strings")
    return output


def _int_alias(mapping: dict[str, Any], names: tuple[str, ...]) -> tuple[int | None, str]:
    present: list[int] = []
    for name in names:
        if name not in mapping:
            continue
        value = mapping[name]
        if isinstance(value, bool) or not isinstance(value, int):
            return None, "invalid"
        if value < 0 or value > MAX_METER_VALUE:
            return None, "invalid"
        present.append(value)
    if not present:
        return None, "missing"
    if len(set(present)) > 1:
        return None, "conflict"
    return present[0], "ok"


def _int_member(mapping: dict[str, Any], names: tuple[str, ...]) -> tuple[int | None, bool]:
    value, state = _int_alias(mapping, names)
    return value, state != "invalid"


def extract_metering(envelope: Any, requested_model: str) -> dict[str, Any]:
    """Extract harness metadata used only for the outer usage sidecar."""
    result: dict[str, Any] = {
        # Never attribute an unverified/ambiguous result to the requested
        # snapshot; keep the measured total but mark the model column clearly.
        "model": "unverified",
        "requested_model": requested_model,
        "actual_model": None,
        "measure": "unknown",
        "has_total": False,
        "total": 0,
        "details": {},
        "issues": [],
    }
    if not isinstance(envelope, dict):
        return result
    model_usage = envelope.get("modelUsage")
    if isinstance(model_usage, dict) and model_usage:
        models = sorted(str(key) for key in model_usage.keys())
        result["details"]["model_count"] = len(models)
        if len(models) > 1:
            result["model"] = "multiple-models"
            result["issues"].append("multiple_models_detected")
        elif not valid_model_key(models[0]):
            result["model"] = "unverified"
            result["issues"].append("model_identity_unverified")
        else:
            result["actual_model"] = models[0]
            result["model"] = models[0]
            if models[0] != requested_model:
                result["issues"].append("model_drift_detected")
    else:
        result["model"] = "unverified"
        result["issues"].append("model_identity_unverified")

    usage = envelope.get("usage")
    if not isinstance(usage, dict):
        return result
    input_tokens, input_state = _int_alias(
        usage, ("input_tokens", "inputTokens"))
    output_tokens, output_state = _int_alias(
        usage, ("output_tokens", "outputTokens"))
    cache_create, cache_create_state = _int_alias(
        usage, ("cache_creation_input_tokens", "cacheCreationInputTokens"))
    cache_read, cache_read_state = _int_alias(
        usage, ("cache_read_input_tokens", "cacheReadInputTokens"))
    states = (input_state, output_state, cache_create_state, cache_read_state)
    if "invalid" in states:
        result["issues"].append("invalid_usage_fields")
        return result
    if "conflict" in states:
        result["issues"].append("usage_alias_conflict")
        return result
    if input_tokens is None and output_tokens is None:
        return result
    details = result["details"]
    if input_tokens is not None:
        details["input_tokens"] = input_tokens
    if output_tokens is not None:
        details["output_tokens"] = output_tokens
    if cache_create is not None:
        details["cache_creation_input_tokens"] = cache_create
    if cache_read is not None:
        details["cache_read_input_tokens"] = cache_read
    for detail_name, keys in (
        ("num_turns", ("num_turns",)),
        ("duration_ms", ("duration_ms",)),
        ("duration_api_ms", ("duration_api_ms",)),
    ):
        value, valid = _int_member(envelope, keys)
        if not valid:
            result["issues"].append("invalid_usage_fields")
            return result
        if value is not None:
            details[detail_name] = value
    cost = envelope.get("total_cost_usd")
    if isinstance(cost, (int, float)) and not isinstance(cost, bool) and math.isfinite(cost) and cost >= 0:
        micros = int(round(float(cost) * 1_000_000))
        if 0 <= micros <= MAX_METER_VALUE:
            details["cli_reported_cost_usd_micros"] = micros
    if input_tokens is not None and output_tokens is not None:
        total = input_tokens + output_tokens
        if total > MAX_METER_VALUE:
            result["issues"].append("invalid_usage_fields")
            return result
        result["measure"] = "measured"
        result["has_total"] = True
        result["total"] = total
    else:
        # A missing field is not zero.  Preserve only the known lower bound as
        # partial so it cannot enter complete-cost comparisons.
        known = (input_tokens if input_tokens is not None else output_tokens) or 0
        result["measure"] = "partial"
        result["has_total"] = True
        result["total"] = known
    return result


def _parse_envelope(stdout: Any) -> tuple[dict[str, Any] | None, bool]:
    if isinstance(stdout, bytes):
        try:
            stdout = stdout.decode("utf-8")
        except UnicodeDecodeError:
            return None, False
    if not isinstance(stdout, str):
        return None, False
    duplicate = {"found": False}

    def hook(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        value: dict[str, Any] = {}
        for key, item in pairs:
            if key in value:
                duplicate["found"] = True
            value[key] = item
        return value

    try:
        value = json.loads(stdout, object_pairs_hook=hook)
    except json.JSONDecodeError:
        return None, False
    return (value if isinstance(value, dict) else None), duplicate["found"]


def write_usage_sidecar(path: str | None, attempt_id: str, model: str,
                        measure: str, has_total: bool, total: int,
                        details: dict[str, int], source: str = "claude-code-cli") -> None:
    if not path:
        return
    if measure not in ("measured", "estimated", "partial", "unknown"):
        measure = "unknown"
    if measure == "unknown":
        has_total = False
        total = 0
    if not safe_text(model) or not safe_text(source):
        return
    # Sidecar fields are single-line key=value entries; reject control values.
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in attempt_id):
        return
    lines = [
        "schema=capsule-usage-v1",
        f"attempt_id={attempt_id}",
        f"source={source}",
        f"model={model}",
        "unit=tokens",
        f"measure={measure}",
    ]
    if has_total:
        lines.append(f"total={int(total)}")
    lines.append(f"occurred_at_ms={int(time.time() * 1000)}")
    for key in sorted(details):
        value = details[key]
        if (isinstance(value, int) and not isinstance(value, bool)
                and 0 <= value <= MAX_METER_VALUE
                and all(ch.isalnum() or ch == "_" for ch in key)
                and 0 < len(key) <= 64):
            lines.append(f"detail.{key}={value}")
    data = "\n".join(lines) + "\n"
    temporary = f"{path}.tmp.{os.getpid()}"
    try:
        with open(temporary, "w", encoding="utf-8") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.chmod(temporary, 0o600)
        os.replace(temporary, path)
    except OSError:
        try:
            os.unlink(temporary)
        except OSError:
            pass


def _bounded_error(message: str) -> int:
    return fail(message[:240])


def main() -> int:
    raw = sys.stdin.read()
    try:
        job = json.loads(raw)
    except json.JSONDecodeError as error:
        return fail(f"invalid job JSON: {error}")
    if not isinstance(job, dict):
        return fail("job JSON must be an object")

    try:
        model, _, wall_seconds, max_turns = validate_job(job)
    except ValueError as error:
        return fail(str(error))

    usage_path = os.environ.get("CAPSULE_USAGE_PATH") or None
    attempt_id = os.environ.get("CAPSULE_ATTEMPT_ID") or ""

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
        write_usage_sidecar(usage_path, attempt_id, model, "unknown", False, 0, {})
        return fail(f"cannot read prompt: {error}")

    command = build_command(job)
    body = policy_text(job) + "\n\nTask:\n" + prompt
    child_env = {key: value for key, value in os.environ.items()
                 if not key.startswith("CAPSULE_")}

    try:
        with tempfile.TemporaryDirectory(prefix="capsule-claude-task-") as task_dir:
            completed = subprocess.run(
                command,
                input=body.encode("utf-8"),
                capture_output=True,
                timeout=wall_seconds,
                cwd=task_dir,
                env=child_env,
                check=False,
            )
    except subprocess.TimeoutExpired as exc:
        envelope, duplicate_keys = _parse_envelope(getattr(exc, "stdout", None))
        metering = extract_metering(envelope, model)
        if duplicate_keys:
            metering.update({"model": model, "measure": "unknown",
                             "has_total": False, "total": 0,
                             "details": {"metering_conflict": 1}})
        elif metering["measure"] != "unknown":
            metering["measure"] = "partial"
        write_usage_sidecar(
            usage_path, attempt_id, metering["model"], metering["measure"],
            metering["has_total"], metering["total"], metering["details"])
        return fail(f"claude timed out after {wall_seconds}s")
    except FileNotFoundError:
        write_usage_sidecar(usage_path, attempt_id, model, "unknown", False, 0, {})
        return fail("claude executable was not found")
    except OSError:
        write_usage_sidecar(usage_path, attempt_id, model, "unknown", False, 0, {})
        return fail("claude executable could not be started")

    envelope, duplicate_keys = _parse_envelope(completed.stdout)
    metering = extract_metering(envelope, model)
    if duplicate_keys:
        # Duplicate metering keys are ambiguous. Keep the business path
        # separate, but never accept the last value as measured usage.
        metering = {
            "model": "unverified",
            "requested_model": model,
            "actual_model": None,
            "measure": "unknown",
            "has_total": False,
            "total": 0,
            "details": {"metering_conflict": 1},
            "issues": list(metering.get("issues", [])) + ["duplicate_json_keys"],
        }
    errors: list[str] = []
    if completed.returncode != 0:
        errors.append(f"claude exited with status {completed.returncode}")
    if envelope is None:
        errors.append("claude output is not JSON")
    else:
        if envelope.get("is_error"):
            errors.append(
                f"claude reported an error (status={envelope.get('api_error_status')})")
        if "multiple_models_detected" in metering["issues"]:
            errors.append("claude used multiple models; fixed single-model policy violated")
        if "model_drift_detected" in metering["issues"]:
            errors.append(
                f"model drift: requested {model} but returned {metering.get('actual_model')}")
        if "model_identity_unverified" in metering["issues"]:
            errors.append("claude did not report modelUsage; returned model cannot be verified")
        num_turns = envelope.get("num_turns")
        if isinstance(num_turns, bool) or not isinstance(num_turns, int) or num_turns < 0:
            errors.append("claude did not report a valid turn count; hard turn limit cannot be verified")
        elif num_turns > max_turns:
            errors.append(
                f"claude exceeded hard turn limit (num_turns={num_turns}, max_turns={max_turns})")
        if "usage_alias_conflict" in metering["issues"]:
            metering["measure"] = "unknown"
            metering["has_total"] = False
            metering["total"] = 0
            metering["details"] = {"metering_conflict": 1}
        if "invalid_usage_fields" in metering["issues"]:
            metering["measure"] = "unknown"
            metering["has_total"] = False
            metering["total"] = 0
            metering["details"] = {
                key: value for key, value in metering["details"].items()
                if key in ("model_count",)}

    if errors:
        write_usage_sidecar(
            usage_path, attempt_id, metering["model"], metering["measure"],
            metering["has_total"], metering["total"], metering["details"])
        return _bounded_error("; ".join(errors))

    assert envelope is not None
    try:
        output = validate_output(extract_output(envelope))
    except ValueError as error:
        write_usage_sidecar(
            usage_path, attempt_id, metering["model"], metering["measure"],
            metering["has_total"], metering["total"], metering["details"])
        return fail(str(error))

    write_usage_sidecar(
        usage_path, attempt_id, metering["model"], metering["measure"],
        metering["has_total"], metering["total"], metering["details"])
    print(json.dumps(output, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
