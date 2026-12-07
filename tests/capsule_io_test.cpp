#include "capsule/artifact.hpp"
#include "capsule/process_agent_runtime.hpp"
#include "capsule/secret.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

namespace sdk = capsule::sdk;

namespace
{
    int check(bool condition, int line)
    {
        return condition ? 0 : line;
    }

    std::string tempRoot()
    {
        return "/tmp/capsule_io_test_" +
               std::to_string(static_cast<long long>(getpid()));
    }
}

int main()
{
    const std::string root = tempRoot();
    std::remove((root + "/dir/a.txt").c_str());
    std::remove((root + "/dir/a.txt.meta").c_str());
    std::remove((root + "/secret").c_str());
    rmdir((root + "/dir").c_str());
    rmdir(root.c_str());

    sdk::FilesystemArtifactStore artifacts(root);
    if (int line = check(artifacts.ok(), __LINE__))
        return line;

    sdk::Artifact artifact;
    artifact.key = "dir/a.txt";
    artifact.content_type = "text/plain";
    artifact.metadata_json = "{\"kind\":\"test\"}";
    artifact.data = "hello";
    if (int line = check(artifacts.put(artifact), __LINE__))
        return line;

    sdk::Artifact loaded;
    if (int line = check(artifacts.get(artifact.key, loaded), __LINE__))
        return line;
    if (int line = check(loaded.data == "hello", __LINE__))
        return line;
    if (int line = check(loaded.content_type == "text/plain", __LINE__))
        return line;
    if (int line = check(artifacts.list("dir/").size() == 1, __LINE__))
        return line;
    if (int line = check(!sdk::FilesystemArtifactStore::validKey("../escape"), __LINE__))
        return line;
    if (int line = check(artifacts.remove(artifact.key), __LINE__))
        return line;

    setenv("CAPSULE_TEST_SECRET", "env-value", 1);
    sdk::EnvSecretProvider envSecrets({"CAPSULE_TEST_SECRET"});
    std::string secret;
    if (int line = check(envSecrets.get("CAPSULE_TEST_SECRET", secret), __LINE__))
        return line;
    if (int line = check(secret == "env-value", __LINE__))
        return line;
    sdk::EnvSecretProvider restricted({});
    if (int line = check(!restricted.get("CAPSULE_TEST_SECRET", secret), __LINE__))
        return line;
    unsetenv("CAPSULE_TEST_SECRET");

    const std::string secretPath = root + "/secret";
    {
        std::ofstream output(secretPath, std::ios::binary);
        output << "file-value";
    }
    if (int line = check(chmod(secretPath.c_str(), 0600) == 0, __LINE__))
        return line;
    sdk::FilesystemSecretProvider fileSecrets(root, true);
    if (int line = check(fileSecrets.get("secret", secret), __LINE__))
        return line;
    if (int line = check(secret == "file-value", __LINE__))
        return line;
    if (int line = check(chmod(secretPath.c_str(), 0644) == 0, __LINE__))
        return line;
    if (int line = check(!fileSecrets.get("secret", secret), __LINE__))
        return line;

    sdk::ProcessSpec process;
    process.executable = "/bin/sh";
    process.args = {"-c", "printf '%s|%s' \"$CAPSULE_AGENT_PROMPT_REF\" \"$CAPSULE_POLICY_SANDBOX\""};
    process.timeout_seconds = 5;
    sdk::ProcessAgentRuntime runtime(process);

    sdk::AgentSpec spec;
    spec.id = "agent-1";
    spec.prompt_ref = "file:///prompt.md";
    spec.policy.sandbox = "read-only";
    sdk::ToolRegistry tools;
    sdk::Budget budget;
    sdk::TraceContext trace;
    sdk::AgentContext context{tools, budget, trace, []() { return false; }};
    sdk::AgentTask task;
    const sdk::AgentResult result = runtime.run(spec, task, context);
    if (int line = check(result.ok, __LINE__))
        return line;
    if (int line = check(result.output_json == "file:///prompt.md|read-only", __LINE__))
        return line;

    sdk::ProcessSpec slowProcess;
    slowProcess.executable = "/bin/sh";
    slowProcess.args = {"-c", "sleep 5"};
    slowProcess.timeout_seconds = 60;
    sdk::ProcessAgentRuntime slowRuntime(slowProcess);

    sdk::AgentSpec slowSpec;
    slowSpec.id = "slow-agent";
    slowSpec.policy.wall_seconds = 1;
    sdk::AgentContext slowContext{tools, budget, trace, []() { return false; }};
    const auto slowStarted = std::chrono::steady_clock::now();
    const sdk::AgentResult slowResult = slowRuntime.run(slowSpec, task, slowContext);
    const auto slowElapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - slowStarted);
    if (int line = check(!slowResult.ok, __LINE__))
        return line;
    if (int line = check(
            slowResult.error.find("timeout after 1s") != std::string::npos,
            __LINE__))
        return line;
    if (int line = check(slowElapsed.count() < 4000, __LINE__))
        return line;

    std::remove(secretPath.c_str());
    rmdir((root + "/dir").c_str());
    rmdir(root.c_str());
    return 0;
}