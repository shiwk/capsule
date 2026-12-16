#include "capsule/sandbox.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

namespace capsule
{
    namespace sdk
    {
        ProcessSpec dockerProcessSpec(const ContainerSpec &spec)
        {
            if (spec.image.empty())
                throw std::invalid_argument("container image is empty");

            ProcessSpec process;
            process.executable = "docker";
            process.args = {"run", "--rm", "-i", "--network",
                            spec.network.empty() ? "none" : spec.network};
            if (!spec.name.empty())
            {
                process.args.push_back("--name");
                process.args.push_back(spec.name);
                process.cleanup_command = {"docker", "rm", "-f", spec.name};
            }

            if (spec.read_only)
                process.args.push_back("--read-only");
            if (!spec.tmpfs.empty())
            {
                process.args.push_back("--tmpfs");
                process.args.push_back(spec.tmpfs);
            }

            process.args.push_back("--cap-drop");
            process.args.push_back("ALL");
            process.args.push_back("--security-opt");
            process.args.push_back("no-new-privileges");

            if (spec.pids_limit > 0)
            {
                process.args.push_back("--pids-limit");
                process.args.push_back(std::to_string(spec.pids_limit));
            }
            if (!spec.memory.empty())
            {
                process.args.push_back("--memory");
                process.args.push_back(spec.memory);
            }
            if (!spec.cpus.empty())
            {
                process.args.push_back("--cpus");
                process.args.push_back(spec.cpus);
            }
            if (!spec.user.empty())
            {
                process.args.push_back("--user");
                process.args.push_back(spec.user);
            }

            for (const auto &mount : spec.mounts)
            {
                if (mount.host_path.empty() || mount.container_path.empty())
                    throw std::invalid_argument("container mount path is empty");
                process.args.push_back("-v");
                process.args.push_back(
                    mount.host_path + ":" + mount.container_path +
                    (mount.read_only ? ":ro" : ""));
            }

            if (!spec.workdir.empty())
            {
                process.args.push_back("-w");
                process.args.push_back(spec.workdir);
            }

            std::vector<std::string> env_names;
            for (const auto &name : spec.env_allowlist)
            {
                if (std::find(env_names.begin(), env_names.end(), name) ==
                    env_names.end())
                    env_names.push_back(name);
            }
            for (const auto &entry : spec.env)
            {
                if (std::find(env_names.begin(), env_names.end(), entry.first) ==
                    env_names.end())
                    env_names.push_back(entry.first);
            }
            for (const auto &name : env_names)
            {
                process.args.push_back("-e");
                process.args.push_back(name);
            }

            process.args.push_back(spec.image);
            process.args.insert(process.args.end(), spec.command.begin(),
                               spec.command.end());

            process.env_allowlist = spec.env_allowlist;
            process.env = spec.env;
            process.timeout_seconds = spec.timeout_seconds;
            process.max_output_bytes = spec.max_output_bytes;
            process.pass_payload_on_stdin = true;
            return process;
        }
    }
}