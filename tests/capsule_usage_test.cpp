#include "capsule/agent.hpp"
#include "capsule/process_agent_runtime.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace sdk = capsule::sdk;

namespace
{
    int check(bool condition, int line)
    {
        return condition ? 0 : line;
    }

    const char *kScript = R"SH(#!/bin/sh
cat >/dev/null
case "$USAGE_TEST_CASE" in
  success)
    {
      printf 'schema=capsule-usage-v1\n'
      printf 'attempt_id=%s\n' "$CAPSULE_ATTEMPT_ID"
      printf 'source=claude-code-cli\n'
      printf 'model=test-model\n'
      printf 'unit=tokens\n'
      printf 'measure=measured\n'
      printf 'total=300\n'
      printf 'occurred_at_ms=1234\n'
      printf 'detail.input_tokens=200\n'
      printf 'detail.output_tokens=100\n'
    } > "$CAPSULE_USAGE_PATH"
    printf '{"output":"ok"}'
    exit 0
    ;;
  mismatched)
    {
      printf 'schema=capsule-usage-v1\n'
      printf 'attempt_id=wrong-attempt\n'
      printf 'source=claude-code-cli\n'
      printf 'model=test-model\n'
      printf 'unit=tokens\n'
      printf 'measure=measured\n'
      printf 'total=9\n'
    } > "$CAPSULE_USAGE_PATH"
    printf '{"output":"ok"}'
    exit 0
    ;;
  malformed)
    {
      printf 'schema=capsule-usage-v1\n'
      printf 'attempt_id=%s\n' "$CAPSULE_ATTEMPT_ID"
      printf 'unexpected=1\n'
    } > "$CAPSULE_USAGE_PATH"
    printf '{"output":"ok"}'
    exit 0
    ;;
  invalid_value)
    {
      printf 'schema=capsule-usage-v1\n'
      printf 'attempt_id=%s\n' "$CAPSULE_ATTEMPT_ID"
      printf 'source=claude-code-cli\n'
      printf 'model=test-model\n'
      printf 'unit=tokens\n'
      printf 'measure=measured\n'
      printf 'total=-5\n'
    } > "$CAPSULE_USAGE_PATH"
    printf '{"output":"ok"}'
    exit 0
    ;;
  missing)
    printf '{"output":"ok"}'
    exit 0
    ;;
  legacy)
    printf '{"output":"legacy","usage":{"unit":"tokens","total":999999}}'
    exit 0
    ;;
  failure)
    {
      printf 'schema=capsule-usage-v1\n'
      printf 'attempt_id=%s\n' "$CAPSULE_ATTEMPT_ID"
      printf 'source=claude-code-cli\n'
      printf 'model=test-model\n'
      printf 'unit=tokens\n'
      printf 'measure=measured\n'
      printf 'total=111\n'
    } > "$CAPSULE_USAGE_PATH"
    printf '{"output":"failed"}'
    exit 7
    ;;
  timeout)
    {
      printf 'schema=capsule-usage-v1\n'
      printf 'attempt_id=%s\n' "$CAPSULE_ATTEMPT_ID"
      printf 'source=claude-code-cli\n'
      printf 'model=test-model\n'
      printf 'unit=tokens\n'
      printf 'measure=partial\n'
      printf 'total=222\n'
    } > "$CAPSULE_USAGE_PATH"
    sleep 5
    exit 0
    ;;
  ordinary)
    {
      printf 'schema=capsule-usage-v1\n'
      printf 'attempt_id=%s\n' "$CAPSULE_ATTEMPT_ID"
      printf 'source=ordinary-process\n'
      printf 'model=test-model\n'
      printf 'unit=tokens\n'
      printf 'measure=measured\n'
      printf 'total=72\n'
    } > "$CAPSULE_USAGE_PATH"
    printf '{"output":"ok"}'
    exit 0
    ;;
  symlink)
    ln -s "$TEST_SIDECAR_TARGET" "$CAPSULE_USAGE_PATH"
    printf '{"output":"ok"}'
    exit 0
    ;;
  oversized)
    dd if=/dev/zero of="$CAPSULE_USAGE_PATH" bs=1024 count=70 2>/dev/null
    printf '{"output":"ok"}'
    exit 0
    ;;
esac
exit 2
)SH";

    struct Env
    {
        sdk::AgentSpec spec;
        sdk::ToolRegistry tools;
        sdk::Budget budget;
        sdk::TraceContext trace;
        sdk::AgentTask task;
    };

    Env makeEnv(const std::string &mode)
    {
        Env env;
        env.spec.id = "agent-1";
        env.spec.policy.wall_seconds = 5;
        env.trace.trace_id = "flow-1";
        env.trace.attempt_id = "job-1-lease-1";
        env.task.input_json = "{}";
        (void)mode;
        return env;
    }

    sdk::AgentResult runCase(const std::string &scriptPath,
                             const std::string &mode,
                             int wallSeconds = 5, bool trust = true,
                             const std::vector<std::pair<std::string, std::string>>
                                 &extraEnv = {})
    {
        sdk::ProcessSpec process;
        process.executable = "/bin/sh";
        process.args = {scriptPath, mode};
        process.timeout_seconds = wallSeconds;
        process.env.emplace_back("USAGE_TEST_CASE", mode);
        for (const auto &entry : extraEnv)
            process.env.emplace_back(entry.first, entry.second);
        sdk::ProcessAgentRuntime runtime(process, trust);
        Env env = makeEnv(mode);
        env.spec.policy.wall_seconds = wallSeconds;
        sdk::AgentContext context{
            env.tools, env.budget, env.trace, []() { return false; }};
        return runtime.run(env.spec, env.task, context);
    }
}

int main()
{
    const std::string scriptPath =
        "/tmp/capsule_usage_test_" + std::to_string(static_cast<long long>(getpid())) + ".sh";
    {
        std::ofstream output(scriptPath, std::ios::binary | std::ios::trunc);
        output << kScript;
    }
    if (int line = check(chmod(scriptPath.c_str(), 0700) == 0, __LINE__))
        return line;

    const sdk::AgentResult success = runCase(scriptPath, "success");
    if (int line = check(success.ok, __LINE__))
        return line;
    if (int line = check(success.output_json == "{\"output\":\"ok\"}", __LINE__))
        return line;
    if (int line = check(success.usage.present, __LINE__))
        return line;
    if (int line = check(success.usage.source == "claude-code-cli", __LINE__))
        return line;
    if (int line = check(success.usage.model == "test-model", __LINE__))
        return line;
    if (int line = check(success.usage.unit == "tokens", __LINE__))
        return line;
    if (int line = check(success.usage.measure == "measured", __LINE__))
        return line;
    if (int line = check(success.usage.has_total && success.usage.total == 300, __LINE__))
        return line;
    if (int line = check(success.usage.event_id
            == "flow-1/job-1-lease-1/claude-code-usage", __LINE__))
        return line;
    if (int line = check(success.usage.occurred_at_ms == 1234, __LINE__))
        return line;
    if (int line = check(success.usage.details.count("input_tokens") == 1
            && success.usage.details.at("input_tokens") == 200
            && success.usage.details.at("output_tokens") == 100, __LINE__))
        return line;

    const sdk::AgentResult mismatched = runCase(scriptPath, "mismatched");
    if (int line = check(mismatched.ok && !mismatched.usage.present, __LINE__))
        return line;
    const sdk::AgentResult malformed = runCase(scriptPath, "malformed");
    if (int line = check(malformed.ok && !malformed.usage.present, __LINE__))
        return line;
    const sdk::AgentResult invalid = runCase(scriptPath, "invalid_value");
    if (int line = check(invalid.ok && !invalid.usage.present, __LINE__))
        return line;
    const sdk::AgentResult missing = runCase(scriptPath, "missing");
    if (int line = check(missing.ok && !missing.usage.present, __LINE__))
        return line;
    const sdk::AgentResult legacy = runCase(scriptPath, "legacy");
    if (int line = check(legacy.ok && !legacy.usage.present, __LINE__))
        return line;
    if (int line = check(legacy.output_json.find("999999") != std::string::npos, __LINE__))
        return line;

    const sdk::AgentResult failure = runCase(scriptPath, "failure");
    if (int line = check(!failure.ok, __LINE__))
        return line;
    if (int line = check(failure.usage.present && failure.usage.has_total
            && failure.usage.total == 111, __LINE__))
        return line;

    const sdk::AgentResult timeout = runCase(scriptPath, "timeout", 1);
    if (int line = check(!timeout.ok, __LINE__))
        return line;
    if (int line = check(timeout.error.find("timeout") != std::string::npos, __LINE__))
        return line;
    if (int line = check(timeout.usage.present && timeout.usage.has_total
            && timeout.usage.total == 222, __LINE__))
        return line;

    // Ordinary process with a same-named environment path cannot enable
    // trusted metering when the host did not opt in.
    const std::string ordinaryPath =
        "/tmp/capsule_usage_ordinary_" + std::to_string(static_cast<long long>(getpid())) + ".v1";
    std::remove(ordinaryPath.c_str());
    const sdk::AgentResult ordinary = runCase(
        scriptPath, "ordinary", 5, false,
        {{"CAPSULE_USAGE_PATH", ordinaryPath},
         {"CAPSULE_ATTEMPT_ID", "job-1-lease-1"}});
    if (int line = check(ordinary.ok && !ordinary.usage.present, __LINE__))
        return line;
    if (int line = check(access(ordinaryPath.c_str(), F_OK) == 0, __LINE__))
        return line;
    std::remove(ordinaryPath.c_str());

    const std::string symlinkTarget =
        "/tmp/capsule_usage_target_" + std::to_string(static_cast<long long>(getpid())) + ".v1";
    const std::string symlinkPath =
        "/tmp/capsule_usage_link_" + std::to_string(static_cast<long long>(getpid())) + ".v1";
    std::remove(symlinkTarget.c_str());
    std::remove(symlinkPath.c_str());
    {
        std::ofstream target(symlinkTarget, std::ios::binary | std::ios::trunc);
        target << "schema=capsule-usage-v1\n"
               << "attempt_id=job-1-lease-1\n"
               << "source=claude-code-cli\n"
               << "model=test-model\n"
               << "unit=tokens\n"
               << "measure=measured\n"
               << "total=88\n";
    }
    const sdk::AgentResult symlinkResult = runCase(
        scriptPath, "symlink", 5, true, {{"TEST_SIDECAR_TARGET", symlinkTarget}});
    if (int line = check(symlinkResult.ok && !symlinkResult.usage.present, __LINE__))
        return line;
    std::remove(symlinkTarget.c_str());
    std::remove(symlinkPath.c_str());

    const sdk::AgentResult oversized = runCase(scriptPath, "oversized");
    if (int line = check(oversized.ok && !oversized.usage.present, __LINE__))
        return line;

    std::remove(scriptPath.c_str());
    return 0;
}
