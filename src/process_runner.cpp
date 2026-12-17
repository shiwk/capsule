#include "capsule/process_runner.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <vector>

#if defined(__APPLE__)
extern char **environ;
#endif

namespace capsule
{
    namespace sdk
    {
        namespace
        {
            bool runCleanupCommand(const ProcessSpec &spec)
            {
                if (spec.cleanup_command.empty())
                    return true;
                const pid_t pid = fork();
                if (pid < 0)
                    return false;
                if (pid == 0)
                {
                    setpgid(0, 0);
                    const int nullFd = ::open("/dev/null", O_WRONLY);
                    if (nullFd >= 0) {
                        dup2(nullFd, STDOUT_FILENO);
                        dup2(nullFd, STDERR_FILENO);
                        close(nullFd);
                    }
                    std::vector<char *> argv;
                    for (const std::string &arg : spec.cleanup_command)
                        argv.push_back(const_cast<char *>(arg.c_str()));
                    argv.push_back(nullptr);
                    execvp(argv[0], argv.data());
                    _exit(127);
                }
                int status = 0;
                while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
                {
                }
                return WIFEXITED(status) && WEXITSTATUS(status) == 0;
            }

            void clearEnvironment()
            {
#if defined(__APPLE__)
                std::vector<std::string> names;
                for (char **entry = environ; entry && *entry; ++entry)
                {
                    const char *equals = std::strchr(*entry, '=');
                    if (equals)
                        names.emplace_back(*entry, equals - *entry);
                }
                for (const auto &name : names)
                    unsetenv(name.c_str());
#else
                clearenv();
#endif
            }

            bool makePipe(int fds[2])
            {
                return pipe(fds) == 0;
            }

            void closeFd(int &fd)
            {
                if (fd >= 0)
                {
                    close(fd);
                    fd = -1;
                }
            }

            void setNonBlocking(int fd)
            {
                const int flags = fcntl(fd, F_GETFL, 0);
                if (flags >= 0)
                    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            }

            std::vector<std::pair<std::string, std::string>> readAllowedEnv(
                const std::vector<std::string> &names)
            {
                std::vector<std::pair<std::string, std::string>> values;
                for (const std::string &name : names)
                {
                    const char *value = std::getenv(name.c_str());
                    if (value)
                        values.emplace_back(name, value);
                }
                return values;
            }
        }

        ProcessOutcome runProcess(
            const ProcessSpec &spec,
            const std::string &payload,
            const std::function<bool()> &cancelled,
            const std::function<bool()> &heartbeat)
        {
            ProcessOutcome outcome;
            if (spec.executable.empty())
            {
                outcome.error = "process executable is empty";
                return outcome;
            }
            if (cancelled && cancelled())
            {
                outcome.cancelled = true;
                outcome.error = "cancelled";
                return outcome;
            }

            int inPipe[2] = {-1, -1};
            int outPipe[2] = {-1, -1};
            int errPipe[2] = {-1, -1};
            if (!makePipe(inPipe) || !makePipe(outPipe) || !makePipe(errPipe))
            {
                closeFd(inPipe[0]);
                closeFd(inPipe[1]);
                closeFd(outPipe[0]);
                closeFd(outPipe[1]);
                closeFd(errPipe[0]);
                closeFd(errPipe[1]);
                outcome.error =
                    std::string("pipe failed: ") + std::strerror(errno);
                return outcome;
            }

            const auto env = readAllowedEnv(spec.env_allowlist);
            const pid_t pid = fork();
            if (pid < 0)
            {
                closeFd(inPipe[0]);
                closeFd(inPipe[1]);
                closeFd(outPipe[0]);
                closeFd(outPipe[1]);
                closeFd(errPipe[0]);
                closeFd(errPipe[1]);
                outcome.error =
                    std::string("fork failed: ") + std::strerror(errno);
                return outcome;
            }

            if (pid == 0)
            {
                setpgid(0, 0);
                dup2(inPipe[0], STDIN_FILENO);
                dup2(outPipe[1], STDOUT_FILENO);
                dup2(errPipe[1], STDERR_FILENO);
                close(inPipe[0]);
                close(inPipe[1]);
                close(outPipe[0]);
                close(outPipe[1]);
                close(errPipe[0]);
                close(errPipe[1]);

                clearEnvironment();
                for (const auto &entry : env)
                    setenv(entry.first.c_str(), entry.second.c_str(), 1);
                for (const auto &entry : spec.env)
                    setenv(entry.first.c_str(), entry.second.c_str(), 1);
                if (!spec.working_dir.empty() &&
                    chdir(spec.working_dir.c_str()) != 0)
                    _exit(126);

                std::vector<char *> argv;
                argv.push_back(const_cast<char *>(spec.executable.c_str()));
                for (const std::string &arg : spec.args)
                    argv.push_back(const_cast<char *>(arg.c_str()));
                argv.push_back(nullptr);
                execvp(spec.executable.c_str(), argv.data());
                _exit(127);
            }

            setpgid(pid, pid);
            closeFd(inPipe[0]);
            closeFd(outPipe[1]);
            closeFd(errPipe[1]);
            setNonBlocking(inPipe[1]);
            setNonBlocking(outPipe[0]);
            setNonBlocking(errPipe[0]);

            const std::size_t maxOutput =
                spec.max_output_bytes > 0 ? spec.max_output_bytes : 64 * 1024;
            std::string stdinPayload =
                spec.pass_payload_on_stdin ? payload : std::string();
            std::size_t stdinOffset = 0;
            bool stdinOpen = !stdinPayload.empty();
            if (!stdinOpen)
                closeFd(inPipe[1]);

            const int timeoutSeconds = std::max(1, spec.timeout_seconds);
            const auto deadline = std::chrono::steady_clock::now() +
                                  std::chrono::seconds(timeoutSeconds);
            auto lastHeartbeat = std::chrono::steady_clock::now();
            bool childDone = false;
            bool timedOut = false;
            int status = 0;
            char buffer[4096];

            bool stdoutOverflow = false;
            auto drain = [&](int fd, std::string &target, bool stdoutStream) {
                while (fd >= 0)
                {
                    const ssize_t readCount = read(fd, buffer, sizeof(buffer));
                    if (readCount > 0)
                    {
                        const std::size_t count =
                            static_cast<std::size_t>(readCount);
                        std::size_t &total = stdoutStream
                            ? outcome.stdout_bytes : outcome.stderr_bytes;
                        total += count;
                        if (target.size() < maxOutput)
                        {
                            const std::size_t room = maxOutput - target.size();
                            target.append(buffer, std::min(room, count));
                        }
                        if (total > maxOutput)
                        {
                            if (stdoutStream) {
                                stdoutOverflow = true;
                                outcome.output_truncated = true;
                            } else {
                                outcome.error_truncated = true;
                            }
                        }
                        continue;
                    }
                    if (readCount == 0)
                        return;
                    if (errno == EAGAIN || errno == EWOULDBLOCK)
                        return;
                    return;
                }
            };

            while (!childDone)
            {
                if (cancelled && cancelled())
                {
                    outcome.cancelled = true;
                    kill(-pid, SIGKILL);
                    break;
                }
                if (std::chrono::steady_clock::now() >= deadline)
                {
                    timedOut = true;
                    kill(-pid, SIGKILL);
                    break;
                }
                if (heartbeat &&
                    std::chrono::steady_clock::now() - lastHeartbeat >=
                        std::chrono::seconds(1))
                {
                    if (!heartbeat())
                    {
                        outcome.cancelled = true;
                        kill(-pid, SIGKILL);
                        break;
                    }
                    lastHeartbeat = std::chrono::steady_clock::now();
                }

                struct pollfd fds[3];
                int count = 0;
                const int outIndex = count;
                fds[count++] = {outPipe[0], POLLIN, 0};
                const int errIndex = count;
                fds[count++] = {errPipe[0], POLLIN, 0};
                int inIndex = -1;
                if (stdinOpen)
                {
                    inIndex = count;
                    fds[count++] = {inPipe[1], POLLOUT, 0};
                }

                const int ready = poll(fds, count, 50);
                if (ready > 0)
                {
                    if (fds[outIndex].revents & (POLLIN | POLLHUP))
                        drain(outPipe[0], outcome.output, true);
                    if (fds[errIndex].revents & (POLLIN | POLLHUP))
                        drain(errPipe[0], outcome.error, false);
                    if (inIndex >= 0 &&
                        fds[inIndex].revents & (POLLOUT | POLLERR))
                    {
                        const ssize_t written = write(
                            inPipe[1], stdinPayload.data() + stdinOffset,
                            stdinPayload.size() - stdinOffset);
                        if (written > 0)
                            stdinOffset += static_cast<std::size_t>(written);
                        if (stdinOffset >= stdinPayload.size() ||
                            (written < 0 && errno != EAGAIN &&
                             errno != EWOULDBLOCK))
                        {
                            stdinOpen = false;
                            closeFd(inPipe[1]);
                        }
                    }
                }

                const pid_t waited = waitpid(pid, &status, WNOHANG);
                if (waited == pid)
                    childDone = true;
            }

            if (timedOut || outcome.cancelled)
                waitpid(pid, &status, 0);
            else if (childDone)
                kill(-pid, SIGKILL);
            drain(outPipe[0], outcome.output, true);
            drain(errPipe[0], outcome.error, false);
            closeFd(inPipe[1]);
            closeFd(outPipe[0]);
            closeFd(errPipe[0]);
            const bool cleanupOk = runCleanupCommand(spec);
            if (!cleanupOk) {
                outcome.cleanup_pending = true;
                outcome.ok = false;
                outcome.error = "cleanup_pending: failed to release resources";
            }

            if (outcome.cancelled)
            {
                outcome.ok = false;
                if (outcome.error.empty())
                    outcome.error = "cancelled";
                else if (!outcome.cleanup_pending)
                    outcome.error = "cancelled: " + outcome.error;
                return outcome;
            }
            if (timedOut)
            {
                outcome.ok = false;
                if (!outcome.error.empty() && outcome.error.back() != '\n')
                    outcome.error += "\n";
                outcome.error +=
                    "timeout after " + std::to_string(timeoutSeconds) + "s";
                return outcome;
            }

            if (outcome.cleanup_pending)
                return outcome;

            if (stdoutOverflow || outcome.output_truncated)
            {
                outcome.ok = false;
                outcome.error = "output_limit_exceeded";
                return outcome;
            }

            if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
            {
                outcome.ok = true;
                return outcome;
            }

            if (WIFEXITED(status))
                outcome.exit_code = WEXITSTATUS(status);
            else if (WIFSIGNALED(status))
                outcome.exit_code = 128 + WTERMSIG(status);

            if (outcome.error.empty())
                outcome.error = "exit code " +
                                std::to_string(outcome.exit_code);
            return outcome;
        }
    }
}