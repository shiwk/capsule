#ifndef CAPSULE_SANDBOX_HPP
#define CAPSULE_SANDBOX_HPP

#include "capsule/process_runner.hpp"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace capsule
{
    namespace sdk
    {
        struct ContainerMount
        {
            std::string host_path;
            std::string container_path;
            bool read_only = true;
        };

        struct ContainerSpec
        {
            std::string image;
            // Optional explicit container name. A unique name lets a caller
            // force-clean a container left behind when the docker CLI itself
            // is killed.
            std::string name;
            std::vector<std::string> command;
            std::vector<ContainerMount> mounts;
            std::string workdir;
            std::string network = "none";
            bool read_only = true;
            std::string tmpfs = "/tmp:rw,noexec,nosuid,size=64m";
            std::string memory = "512m";
            std::string cpus = "0.5";
            int pids_limit = 128;
            std::string user;
            std::vector<std::string> env_allowlist;
            std::vector<std::pair<std::string, std::string>> env;
            int timeout_seconds = 300;
            std::size_t max_output_bytes = 64 * 1024;
        };

        // Build a ProcessSpec that invokes `docker run -i` with a restricted
        // container. The container receives the task payload on stdin and
        // returns stdout/stderr through the existing ProcessRunner.
        ProcessSpec dockerProcessSpec(const ContainerSpec &spec);
    }
}

#endif