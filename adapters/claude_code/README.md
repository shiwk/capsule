# Claude Code harness worker

`claude_worker.py` is the stdin/stdout adapter between Capsule/Takt and
headless Claude Code.

```text
Takt job JSON --stdin--> claude_worker.py --> claude -p --output-format json
                                      <-- agent output JSON --stdout
```

## Run

```bash
cat job.json | ./claude_worker.py
```

Takt/Capsule:

```bash
takt_runner_app \
  --runtime capsule \
  --capsule-worker /path/to/capsule/adapters/claude_code/claude_worker.py \
  --capsule-artifact-dir /var/lib/takt/artifacts
```

The worker uses the existing Claude Code login/token plan. It does not read or
print credentials.

## Input

The worker reads the Takt job JSON and uses:

- `prompt_ref` (`file://` or local path) for the task prompt;
- `model` for `--model`;
- `policy.tools` for `--tools` / `--allowedTools`;
- `policy.wall_seconds` as the subprocess timeout;
- `policy.sandbox`, `policy.network`, `max_turns`, `max_children`,
  `max_depth` in the prompt and execution policy text.

`artifact://`, `s3://`, `http://` and `https://` prompt refs are rejected in
this first version; fetch them into the runner workspace first.

## Output

Claude Code is asked for structured output:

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
CAPSULE_CLAUDE_DRY_RUN=1 ./claude_worker.py < job.json
```

The dry run validates the protocol without a model call or billing.

## Current limits

- `policy.sandbox` and `policy.network` are carried into the prompt, not
  enforced by OS/container isolation.
- `max_turns` is advisory; Claude Code has no matching CLI flag in this
  version.
- The worker runs in the runner's current directory; workspace preparation is
  the runner's responsibility.
- stderr from Claude Code is intentionally not forwarded; only the exit status
  is reported.