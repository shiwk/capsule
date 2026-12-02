#ifndef CAPSULE_PROCESS_RUNNER_HPP
#define CAPSULE_PROCESS_RUNNER_HPP

#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace capsule
{
    namespace sdk
    {
        struct ProcessSpec
        {
            std::string executable;
            std::vector<std::string> args;
            std::vector<std::string> env_allowlist;
            std::vector<std::pair<std::string, std::string>> env;
            int timeout_seconds = 60;
            std::size_t max_output_bytes = 64 * 1024;
            std::string working_dir;
            bool pass_payload_on_stdin = true;
        };

        struct ProcessOutcome
        {
            bool ok = false;
            bool cancelled = false;
            int exit_code = 0;
            std::string output;
            std::string error;
        };

        /**
         * Run a fixed argv without a shell.  The child receives only the
         * allowlisted environment plus explicit entries and the payload on
         * stdin.  The callbacks are polled while the child runs; returning
         * false from either one terminates the child.
         */
        ProcessOutcome runProcess(
            const ProcessSpec &spec,
            const std::string &payload,
            const std::function<bool()> &cancelled = std::function<bool()>(),
            const std::function<bool()> &heartbeat = std::function<bool()>());
    }
}

#endif