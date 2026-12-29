# Claude Code harness workers

This directory keeps two explicit stdin/stdout workers:

1. `claude_worker.py` — the original Claude Code adapter contract. Tools,
   `max_turns` and other policy fields keep their previous advisory behavior.
   The original adapter tests remain in `test_claude_worker.py` and pass
   unchanged. This worker does not emit trusted usage.
2. `claude_experiment_worker.py` — R8 hardened worker for the controlled
   experiment (used by Takt `examples/e04`). It keeps the same business output
   JSON contract and is exercised by `test_claude_experiment_worker.py`.

## R8 experiment profile (`claude_experiment_worker.py`)

- Explicit `model` is required and passed as `--model <id>`; no
  `--fallback-model` and no `--max-budget-usd`. Single-model result checking
  compares the returned `modelUsage` key with the request; multiple models or
  a different returned snapshot fail the call as drift while retaining usage
  attributed to the actual returned model.
- `policy.tools` must be empty; `--tools ""` is fixed and `--allowedTools` is
  omitted. Non-empty tools are rejected before CLI launch.
- A positive `policy.max_turns` is passed as `--max-turns <n>`; zero/missing is
  rejected. The returned `num_turns` is checked and exceeding the limit fails.
  The CLI may count structured-output handling as a turn; calibrate before a
  formal run. Wall time is passed as the subprocess timeout and the outer
  Capsule process timeout.
- The CLI runs in a fresh empty temporary working directory with `CAPSULE_*`
  environment variables removed from its environment. The adapter uses
  `-p --output-format json --json-schema ... --safe-mode --strict-mcp-config
  --disable-slash-commands --permission-prompts none --no-session-persistence
  --tools "" --max-turns <n> --model <model>`.
- `--restricted` is deliberately **not** used: the operator's existing
  token-plan route lives in personal tool settings and `--restricted` would
  ignore those settings. `--safe-mode` disables project/skill/MCP/plugin
  customizations while keeping auth/model/settings route behavior. Settings and
  credentials are never read or copied by the worker; admission remains a
  separate operator/brain check.

## Trusted outer metering

Capsule creates a per-call sidecar path and attempt id only when the host has
explicitly enabled trusted metering (`ProcessAgentRuntime(spec, true)`; Takt
runner `--capsule-trusted-metering`; default off). It exports
`CAPSULE_USAGE_PATH` and `CAPSULE_ATTEMPT_ID` to the selected trusted worker.
The experiment worker writes a flat `key=value` sidecar atomically (0600):

```text
schema=capsule-usage-v1
attempt_id=<CAPSULE_ATTEMPT_ID>
source=claude-code-cli
model=<actual-or-requested model>
unit=tokens
measure=measured|estimated|partial|unknown
total=<input_tokens + output_tokens; omit for unknown>
occurred_at_ms=<unix ms>
detail.input_tokens=<n>
detail.output_tokens=<n>
detail.cache_creation_input_tokens=<n>
detail.cache_read_input_tokens=<n>
detail.num_turns=<n>
detail.duration_ms=<n>
detail.duration_api_ms=<n>
detail.cli_reported_cost_usd_micros=<n>   # CLI metadata, not an invoice
```

- Missing one of input/output while the other is known is `partial` with the
  known value as lower bound, never a measured zero-filled total.
- Duplicate JSON keys in the CLI envelope (e.g., two `input_tokens`) make usage
  `unknown` with `detail.metering_conflict=1`; a structurally valid business
  answer is kept separately.
- Model output text/structured business fields never supply usage; extra
  fields such as model-supplied `usage` are rejected by output validation.
- Failed/timed-out CLI runs retain a valid sidecar; missing usage writes
  `measure=unknown`; missing/malformed/mismatched sidecars leave usage
  unreported in Capsule. Legacy workers such as the original `claude_worker.py`
  remain unreported even when trusted metering is enabled.

## Run

```bash
cat job.json | ./claude_experiment_worker.py
```

For an offline end-to-end drill use Takt `examples/e04` (see its README).
Real Claude Code calls require explicit admission review and must not be
started by tests or examples.
