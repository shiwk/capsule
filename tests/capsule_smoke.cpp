#include "capsule/agent.hpp"
#include "capsule/artifact.hpp"
#include "capsule/process_agent_runtime.hpp"
#include "capsule/secret.hpp"
#include "capsule/process_runner.hpp"

#include <atomic>
#include <memory>
#include <string>

namespace sdk = capsule::sdk;

namespace
{
    int check(bool condition, int line)
    {
        return condition ? 0 : line;
    }
}

int main()
{
    // Original aggregate initialization order must stay source compatible.
    sdk::AgentResult legacy{false, "{}", "x", "", true};
    if (int line = check(legacy.cleanup_pending, __LINE__))
        return line;
    if (int line = check(!legacy.usage.present, __LINE__))
        return line;

    sdk::MemoryArtifactStore artifacts;
    sdk::Artifact artifact;
    artifact.key = "reports/a.txt";
    artifact.content_type = "text/plain";
    artifact.data = "hello";
    if (int line = check(artifacts.put(artifact), __LINE__))
        return line;
    sdk::Artifact loaded;
    if (int line = check(artifacts.get(artifact.key, loaded), __LINE__))
        return line;
    if (int line = check(loaded.data == "hello", __LINE__))
        return line;

    sdk::MemorySecretProvider secrets;
    if (int line = check(secrets.add("api_key", "value"), __LINE__))
        return line;
    std::string secret;
    if (int line = check(secrets.get("api_key", secret), __LINE__))
        return line;
    if (int line = check(secret == "value", __LINE__))
        return line;

    sdk::FakeAgentRuntime fake("{\"ok\":true}");
    sdk::ToolRegistry tools;
    sdk::Budget budget;
    sdk::TraceContext trace;
    sdk::AgentSpec spec;
    spec.id = "agent-1";
    spec.role = "test";
    sdk::AgentTask task;
    task.goal = "smoke";
    sdk::AgentContext context{tools, budget, trace, []() { return false; }};
    const sdk::AgentResult fakeResult = fake.run(spec, task, context);
    if (int line = check(fakeResult.ok, __LINE__))
        return line;
    if (int line = check(fakeResult.output_json == "{\"ok\":true}", __LINE__))
        return line;

    sdk::ProcessSpec process;
    process.executable = "/bin/sh";
    process.args = {"-c", "cat"};
    process.timeout_seconds = 5;
    sdk::ProcessAgentRuntime runtime(process);
    task.input_json = "{\"query\":\"hbm\"}";
    const sdk::AgentResult result = runtime.run(spec, task, context);
    if (int line = check(result.ok, __LINE__))
        return line;
    if (int line = check(result.output_json == task.input_json, __LINE__))
        return line;

    // Output that fits exactly is complete; one byte more is a hard failure.
    sdk::ProcessSpec exact;
    exact.executable = "/bin/sh";
    exact.args = {"-c", "printf '1234567890'"};
    exact.max_output_bytes = 10;
    sdk::ProcessOutcome exactOutcome = sdk::runProcess(exact, "");
    if (int line = check(exactOutcome.ok, __LINE__))
        return line;
    if (int line = check(exactOutcome.output == "1234567890", __LINE__))
        return line;
    if (int line = check(exactOutcome.stdout_bytes == 10, __LINE__))
        return line;

    exact.max_output_bytes = 9;
    sdk::ProcessOutcome overflow = sdk::runProcess(exact, "");
    if (int line = check(!overflow.ok, __LINE__))
        return line;
    if (int line = check(overflow.output_truncated, __LINE__))
        return line;
    if (int line = check(overflow.error == "output_limit_exceeded", __LINE__))
        return line;
    if (int line = check(overflow.stdout_bytes == 10, __LINE__))
        return line;

    sdk::ProcessSpec large;
    large.executable = "/bin/sh";
    large.args = {"-c", "i=0; while [ $i -lt 7000 ]; do printf '1234567890'; i=$((i+1)); done"};
    sdk::ProcessOutcome largeOutcome = sdk::runProcess(large, "");
    if (int line = check(!largeOutcome.ok, __LINE__))
        return line;
    if (int line = check(largeOutcome.stdout_bytes == 70000, __LINE__))
        return line;
    if (int line = check(largeOutcome.error == "output_limit_exceeded", __LINE__))
        return line;


    // Cleanup failure must not be overwritten by a normal exit, and must
    // survive cancellation/timeout and the ProcessAgentRuntime adapter.
    sdk::ProcessSpec cleanupSpec;
    cleanupSpec.executable = "/usr/bin/true";
    cleanupSpec.timeout_seconds = 5;
    cleanupSpec.cleanup_command = {"/usr/bin/true"};
    sdk::ProcessOutcome cleanupOk = sdk::runProcess(cleanupSpec, "");
    if (int line = check(cleanupOk.ok && !cleanupOk.cleanup_pending, __LINE__))
        return line;

    cleanupSpec.cleanup_command = {"/usr/bin/false"};
    sdk::ProcessOutcome cleanupFailed = sdk::runProcess(cleanupSpec, "");
    if (int line = check(!cleanupFailed.ok, __LINE__))
        return line;
    if (int line = check(cleanupFailed.cleanup_pending, __LINE__))
        return line;
    if (int line = check(cleanupFailed.error.find("cleanup_pending") != std::string::npos,
                         __LINE__))
        return line;

    sdk::ProcessSpec cancelSpec;
    cancelSpec.executable = "/bin/sh";
    cancelSpec.args = {"-c", "sleep 30"};
    cancelSpec.timeout_seconds = 5;
    cancelSpec.cleanup_command = {"/usr/bin/false"};
    auto polls = std::make_shared<std::atomic<int>>(0);
    sdk::ProcessOutcome cancelOutcome = sdk::runProcess(
        cancelSpec, "", [polls] { return polls->fetch_add(1) >= 3; });
    if (int line = check(cancelOutcome.cancelled, __LINE__))
        return line;
    if (int line = check(!cancelOutcome.ok && cancelOutcome.cleanup_pending, __LINE__))
        return line;
    if (int line = check(cancelOutcome.error.find("cleanup_pending") != std::string::npos,
                         __LINE__))
        return line;

    sdk::ProcessSpec timeoutSpec;
    timeoutSpec.executable = "/bin/sh";
    timeoutSpec.args = {"-c", "sleep 30"};
    timeoutSpec.timeout_seconds = 1;
    timeoutSpec.cleanup_command = {"/usr/bin/false"};
    sdk::ProcessOutcome timeoutOutcome = sdk::runProcess(timeoutSpec, "");
    if (int line = check(!timeoutOutcome.ok && timeoutOutcome.cleanup_pending, __LINE__))
        return line;
    if (int line = check(timeoutOutcome.error.find("cleanup_pending") != std::string::npos,
                         __LINE__))
        return line;

    sdk::ProcessAgentRuntime cleanupRuntime(cleanupSpec);
    sdk::TraceContext cleanupTrace;
    sdk::AgentContext cleanupContext{
        tools, budget, cleanupTrace, []() { return false; }};
    sdk::AgentResult cleanupResult = cleanupRuntime.run(spec, task, cleanupContext);
    if (int line = check(!cleanupResult.ok && cleanupResult.cleanup_pending, __LINE__))
        return line;
    if (int line = check(cleanupResult.error.find("cleanup_pending") != std::string::npos,
                         __LINE__))
        return line;

    return 0;
}