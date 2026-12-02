#include "capsule/agent.hpp"
#include "capsule/artifact.hpp"
#include "capsule/process_agent_runtime.hpp"
#include "capsule/secret.hpp"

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

    return 0;
}