#include "capsule/sandbox.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

namespace sdk = capsule::sdk;

namespace
{
    bool hasPair(const std::vector<std::string>& args,
                 const std::string& first,
                 const std::string& second)
    {
        for (std::size_t i = 0; i + 1 < args.size(); ++i)
        {
            if (args[i] == first && args[i + 1] == second)
                return true;
        }
        return false;
    }

    int check(bool condition, int line)
    {
        return condition ? 0 : line;
    }
}

int main()
{
    sdk::ContainerSpec spec;
    spec.image = "example/sandbox:1";
    spec.command = {"python3", "/capsule/worker.py"};
    spec.mounts.push_back({"/host/capsule", "/capsule", true});
    spec.mounts.push_back({"/host/work", "/workspace", false});
    spec.workdir = "/workspace";
    spec.user = "65534:65534";
    spec.env_allowlist = {"PATH", "HOME"};
    spec.env = {{"CAPSULE_MODE", "test"}};
    spec.timeout_seconds = 42;
    spec.max_output_bytes = 1234;

    const sdk::ProcessSpec process = sdk::dockerProcessSpec(spec);
    if (int line = check(process.executable == "docker", __LINE__))
        return line;
    if (int line = check(process.args.size() > 5, __LINE__))
        return line;
    if (int line = check(process.args[0] == "run", __LINE__))
        return line;
    if (int line = check(process.args[1] == "--rm", __LINE__))
        return line;
    if (int line = check(process.args[2] == "-i", __LINE__))
        return line;
    if (int line = check(hasPair(process.args, "--network", "none"), __LINE__))
        return line;
    if (int line = check(std::find(process.args.begin(), process.args.end(), "--read-only") != process.args.end(), __LINE__))
        return line;
    if (int line = check(hasPair(process.args, "--cap-drop", "ALL"), __LINE__))
        return line;
    if (int line = check(hasPair(process.args, "--security-opt", "no-new-privileges"), __LINE__))
        return line;
    if (int line = check(hasPair(process.args, "--pids-limit", "128"), __LINE__))
        return line;
    if (int line = check(hasPair(process.args, "--memory", "512m"), __LINE__))
        return line;
    if (int line = check(hasPair(process.args, "--cpus", "0.5"), __LINE__))
        return line;
    if (int line = check(hasPair(process.args, "--user", "65534:65534"), __LINE__))
        return line;
    if (int line = check(hasPair(process.args, "-v", "/host/capsule:/capsule:ro"), __LINE__))
        return line;
    if (int line = check(hasPair(process.args, "-v", "/host/work:/workspace"), __LINE__))
        return line;
    if (int line = check(hasPair(process.args, "-w", "/workspace"), __LINE__))
        return line;
    if (int line = check(hasPair(process.args, "-e", "PATH"), __LINE__))
        return line;
    if (int line = check(hasPair(process.args, "-e", "HOME"), __LINE__))
        return line;
    if (int line = check(hasPair(process.args, "-e", "CAPSULE_MODE"), __LINE__))
        return line;
    if (int line = check(process.args[process.args.size() - 3] == "example/sandbox:1", __LINE__))
        return line;
    if (int line = check(process.args[process.args.size() - 2] == "python3", __LINE__))
        return line;
    if (int line = check(process.args[process.args.size() - 1] == "/capsule/worker.py", __LINE__))
        return line;
    if (int line = check(process.timeout_seconds == 42, __LINE__))
        return line;
    if (int line = check(process.max_output_bytes == 1234, __LINE__))
        return line;
    if (int line = check(process.pass_payload_on_stdin, __LINE__))
        return line;

    sdk::ContainerSpec noReadOnly;
    noReadOnly.image = "image";
    noReadOnly.command = {"cat"};
    noReadOnly.read_only = false;
    const sdk::ProcessSpec writable = sdk::dockerProcessSpec(noReadOnly);
    if (int line = check(std::find(writable.args.begin(), writable.args.end(), "--read-only") == writable.args.end(), __LINE__))
        return line;

    bool threw = false;
    try
    {
        sdk::ContainerSpec empty;
        sdk::dockerProcessSpec(empty);
    }
    catch (const std::invalid_argument&)
    {
        threw = true;
    }
    if (int line = check(threw, __LINE__))
        return line;

    return 0;
}