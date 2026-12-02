# Capsule

Capsule is the agent runtime SDK. It is not a scheduler and not an event bus.
It provides the bounded execution layer used by agent runners and embedded
applications:

- `AgentRuntime` — the harness port;
- `AgentSpec` / `AgentTask` / `AgentResult` — runtime contracts;
- `ToolRegistry` / `Budget` / `TraceContext` — execution context;
- `ProcessRunner` / `ProcessAgentRuntime` — harness process adapter;
- `ArtifactStore` — memory and filesystem artifacts;
- `SecretProvider` — memory, env-allowlist and owner-only file secrets.

## Where it sits

```text
Takt Controller   scheduling / flow / job / lease / quota
        │
        ▼
Takt Runner       lease loop, sandbox, progress
        │
        ▼
Capsule           AgentRuntime SDK
        │
        ▼
Claude Code / Codex / process / fake
```

Capsule does not own:

- Flow, Job, Lease, Quota, Retry or Cancel;
- the event bus;
- prompt or product business logic;
- model credentials in scheduler state.

An application can also embed Capsule directly, for example as an agent role on
Granada's event bus, but that adapter belongs to the application, not to
Capsule.

## Build

```bash
cmake -S . -B /tmp/capsule-build -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/capsule-build --parallel
ctest --test-dir /tmp/capsule-build --output-on-failure
```

The smoke test covers artifacts, secrets, the fake runtime and a POSIX process
runtime round-trip. It does not call a model or the network.

## Status

First version: contracts, fake and process runtimes, artifact and secret
adapters. Not yet included: Claude Code / Codex specific adapters, container
sandbox, budget enforcement, artifact URI store and remote runtime transport.

## Rules

- Capsule never depends on Takt or Granada.
- Capsule never decides what runs or when.
- Capsule never stores credentials in task payloads or logs.
- Product adapters and prompts live in the consuming application.