# Codex harness worker

`codex_worker.py` is the stdin/stdout adapter between Capsule and headless
Codex.

```text
job JSON --stdin--> codex_worker.py --> codex exec
                              <-- agent output JSON --stdout
```

## Run

```bash
cat job.json | ./codex_worker.py
```

Host integration:

```bash
<host-runner> --runtime capsule \
  --capsule-worker /path/to/capsule/adapters/codex/codex_worker.py \
  --capsule-artifact-dir /var/lib/capsule/artifacts
```

The worker uses the existing Codex login and never reads or prints credentials.

## Input

The worker reads the job JSON and uses:

- `prompt_ref` (`file://` or local path) for the task prompt;
- `model` for `--model`;
- `policy.sandbox` for `--sandbox` (`read-only`, `workspace-write`, or
  `danger-full-access`);
- `policy.wall_seconds` as the subprocess timeout;
- `policy.network`, `policy.tools`, `max_turns`, `max_children`, `max_depth`
  in the execution policy text.

`artifact://`, `s3://`, `http://` and `https://` prompt refs are rejected in
this version; fetch them into the runner workspace first.

## Output

Codex is asked for structured output through `--output-schema`, and the final
message is read from `--output-last-message`:

```json
{
  "output": "...",
  "summary": "...",
  "artifacts": ["..."]
}
```

Capsule's `CapsuleRuntime` stores this JSON as
`jobs/<job-id>/result.json` in the configured artifact store.

## Dry run

```bash
CAPSULE_CODEX_DRY_RUN=1 ./codex_worker.py < job.json
```

The dry run validates the protocol without a model call or billing.

## Current limits

- `policy.network` and `policy.tools` are carried into the prompt; Codex does
  not expose a per-tool allowlist equivalent to Claude Code.
- `max_turns` is advisory.
- The worker runs in the runner's current directory unless
  `CAPSULE_CODEX_CWD` is set.
- stderr from Codex is intentionally not forwarded; only the exit status is
  reported.