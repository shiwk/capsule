# Capsule

Capsule is an agent runtime SDK. It provides the bounded execution layer used
by agent runners and embedded applications:

- `AgentRuntime` — the harness port;
- `AgentSpec` / `AgentTask` / `AgentResult` — runtime contracts;
- `Policy` — sandbox/network/tools/max turns/wall time/child limits;
- `ToolRegistry` / `Budget` / `TraceContext` — execution context;
- `ProcessRunner` / `ProcessAgentRuntime` — harness process adapter with
  trusted outer metering sidecar;
- `ContainerSpec` / `dockerProcessSpec` — restricted Docker execution:
  network none, read-only root, tmpfs, cap-drop, no-new-privileges, pids,
  memory and CPU limits;
- `adapters/claude_code/claude_worker.py` — original Claude Code harness
  worker contract;
- `adapters/claude_code/claude_experiment_worker.py` — R8 hardened experiment
  worker with --max-turns, no-tool profile and trusted usage sidecar;
- `adapters/codex/codex_worker.py` — Codex stdin/stdout harness worker;
- `ArtifactStore` — memory and filesystem artifacts;
- `SecretProvider` — memory, env-allowlist and owner-only file secrets.

## Integration

A host process owns scheduling, prompt selection and policy generation. Capsule
executes one bounded `AgentTask` through an `AgentRuntime` adapter:

```text
host process
  → AgentRuntime adapter
  → Claude Code / Codex / process / fake
```

`ProcessAgentRuntime` provides the stdin/stdout adapter used by a host runner.
Applications may embed Capsule directly; any event-loop or role integration
belongs to the embedding application.

## Build

```bash
cmake -S . -B /tmp/capsule-build -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/capsule-build --parallel
ctest --test-dir /tmp/capsule-build --output-on-failure
```

CTest runs six suites: `capsule_smoke` (contracts, fake runtime, process
runtime), `capsule_io_test` (filesystem artifacts, env/file secrets, policy
environment injection, wall-clock termination), `capsule_sandbox_test` (Docker
argv and limits), `capsule_usage_test` (trusted sidecar parsing, failure/timeout
usage preservation, malformed and mismatched rejection, legacy unreported),
`capsule_claude_worker` and `capsule_codex_worker`. The worker suites mock
their CLIs and do not call a model or the network.

`ProcessAgentRuntime` exposes `prompt_ref`, `policy.sandbox`, `policy.network`,
tool names, max turns, wall seconds, max children and max depth through
`CAPSULE_AGENT_*` / `CAPSULE_POLICY_*` environment variables. It also enforces
`policy.wall_seconds` as the child-process timeout, falling back to
`budget.max_seconds`. Policy generation still belongs to the caller.

For trusted outer metering, the host must explicitly construct
`ProcessAgentRuntime(spec, true)` (Takt runner:
`--capsule-trusted-metering`); the default is **off**. Only when enabled does
the runtime create a per-call temporary directory, pass `CAPSULE_USAGE_PATH` /
`CAPSULE_ATTEMPT_ID`, and read a strict versioned `capsule-usage-v1` sidecar
bound to the attempt id (regular file, owner-checked, no symlink, bounded
64 KiB). Ordinary processes and same-named environment variables cannot turn
the sidecar into trusted usage when the host has not opted in. Malformed,
mismatched or missing sidecars stay unreported (`present=false`); business
output is never parsed for usage. `policy.wall_seconds` and `policy.max_turns`
remain caller requirements; the R8 experiment worker passes positive
`--max-turns`, checks the returned turn count, rejects tools and verifies
`modelUsage`, while the original `claude_worker.py` keeps its prior contract.

## Status

First version: contracts, fake and process runtimes, Claude Code and Codex
harness workers, a Docker container sandbox primitive, artifact and secret
adapters. Not yet included: prebuilt harness images, step/turn budget
enforcement, artifact URI store and remote runtime transport.

## Rules

- The host owns scheduling, prompt selection and task lifetime.
- The host generates `Policy`; Capsule carries it into the runtime context.
- Credentials are supplied per execution and never persisted by Capsule.
- Harness-specific behavior stays behind an `AgentRuntime` adapter.