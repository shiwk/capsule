#include "capsule/process_agent_runtime.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace capsule
{
    namespace sdk
    {
        namespace
        {
            constexpr std::size_t kMaxUsageSidecarBytes = 64 * 1024;
            constexpr std::size_t kMaxUsageText = 256;
            constexpr std::int64_t kMaxUsageValue = 1'000'000'000'000'000LL;

            bool validUsageText(const std::string &value, bool allowEmpty = false)
            {
                if (value.size() > kMaxUsageText)
                    return false;
                if (value.empty())
                    return allowEmpty;
                for (unsigned char c : value)
                {
                    if (c < 0x20 || c == 0x7f)
                        return false;
                }
                return true;
            }

            bool parseNonNegative(const std::string &text, std::int64_t &out)
            {
                if (text.empty() || text.size() > 18)
                    return false;
                std::int64_t value = 0;
                for (char c : text)
                {
                    if (c < '0' || c > '9')
                        return false;
                    value = value * 10 + (c - '0');
                    if (value > kMaxUsageValue)
                        return false;
                }
                out = value;
                return true;
            }

            std::string usageDirTemplate()
            {
                const char *tmp = std::getenv("TMPDIR");
                std::string base = (tmp && *tmp) ? tmp : "/tmp";
                while (base.size() > 1 && base.back() == '/')
                    base.pop_back();
                return base + "/capsule-usage-XXXXXX";
            }

            std::string createUsageDir()
            {
                std::string pattern = usageDirTemplate();
                std::vector<char> buffer(pattern.begin(), pattern.end());
                buffer.push_back('\0');
                char *created = mkdtemp(buffer.data());
                return created ? std::string(created) : std::string();
            }

            void removeUsageDir(const std::string &directory,
                                const std::string &path)
            {
                if (path.empty() || directory.empty())
                    return;
                std::remove(path.c_str());
                rmdir(directory.c_str());
            }

            bool validDetailKey(const std::string &key)
            {
                if (key.empty() || key.size() > 64)
                    return false;
                for (char c : key)
                {
                    const bool ok = (c >= 'a' && c <= 'z')
                        || (c >= 'A' && c <= 'Z')
                        || (c >= '0' && c <= '9') || c == '_';
                    if (!ok)
                        return false;
                }
                return true;
            }

            // Strict versioned sidecar written by the trusted outer adapter.
            // It carries only metering metadata; business output stays on the
            // process stdout and is never parsed for usage.
            bool readUsageSidecar(const std::string &path,
                                  const std::string &expectedAttemptId,
                                  const TraceContext &trace, Usage &usage)
            {
                struct stat linkInfo;
                if (lstat(path.c_str(), &linkInfo) != 0)
                    return false;
                if (!S_ISREG(linkInfo.st_mode) || linkInfo.st_size < 0
                    || static_cast<std::uint64_t>(linkInfo.st_size)
                        > kMaxUsageSidecarBytes)
                    return false;
                const int fd = open(path.c_str(),
                                    O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
                if (fd < 0)
                    return false;
                struct stat fileInfo;
                if (fstat(fd, &fileInfo) != 0 || !S_ISREG(fileInfo.st_mode)
                    || fileInfo.st_uid != geteuid()
                    || fileInfo.st_size < 0
                    || static_cast<std::uint64_t>(fileInfo.st_size)
                        > kMaxUsageSidecarBytes)
                {
                    close(fd);
                    return false;
                }
                std::string raw;
                raw.reserve(static_cast<std::size_t>(fileInfo.st_size));
                char buffer[4096];
                for (;;)
                {
                    const ssize_t count = read(fd, buffer, sizeof(buffer));
                    if (count == 0)
                        break;
                    if (count < 0)
                    {
                        close(fd);
                        return false;
                    }
                    raw.append(buffer, static_cast<std::size_t>(count));
                    if (raw.size() > kMaxUsageSidecarBytes)
                    {
                        close(fd);
                        return false;
                    }
                }
                close(fd);
                if (raw.find('\0') != std::string::npos)
                    return false;

                std::map<std::string, std::string> fields;
                std::size_t start = 0;
                while (start < raw.size())
                {
                    const std::size_t end = raw.find('\n', start);
                    std::string line = raw.substr(
                        start, end == std::string::npos ? raw.size() - start
                                                        : end - start);
                    start = end == std::string::npos ? raw.size() : end + 1;
                    if (!line.empty() && line.back() == '\r')
                        line.pop_back();
                    if (line.empty())
                        continue;
                    const std::size_t equals = line.find('=');
                    if (equals == std::string::npos || equals == 0)
                        return false;
                    const std::string key = line.substr(0, equals);
                    const std::string value = line.substr(equals + 1);
                    if (fields.count(key))
                        return false;
                    const bool baseKey = key == "schema" || key == "attempt_id"
                        || key == "source" || key == "model" || key == "unit"
                        || key == "measure" || key == "total"
                        || key == "occurred_at_ms" || key == "currency";
                    const bool detailKey = key.rfind("detail.", 0) == 0
                        && validDetailKey(key.substr(7));
                    if (!baseKey && !detailKey)
                        return false;
                    fields[key] = value;
                }

                auto field = [&fields](const char *key) -> std::string
                {
                    const auto it = fields.find(key);
                    return it == fields.end() ? std::string() : it->second;
                };
                if (field("schema") != "capsule-usage-v1")
                    return false;
                const std::string attemptId = field("attempt_id");
                if (attemptId != expectedAttemptId)
                    return false;
                const std::string source = field("source");
                const std::string model = field("model");
                const std::string unit = field("unit");
                const std::string measure = field("measure");
                if (!validUsageText(source) || !validUsageText(model)
                    || !validUsageText(unit))
                    return false;
                if (measure != "measured" && measure != "estimated"
                    && measure != "partial" && measure != "unknown")
                    return false;

                Usage parsed;
                parsed.present = true;
                parsed.source = source;
                parsed.event_id =
                    scopedUsageEventId(trace, "claude-code-usage");
                parsed.model = model;
                parsed.unit = unit;
                parsed.measure = measure;
                parsed.has_total = false;
                parsed.total = 0;
                if (measure == "unknown")
                {
                    if (fields.count("total"))
                        return false;
                }
                else
                {
                    if (!fields.count("total"))
                        return false;
                    if (!parseNonNegative(field("total"), parsed.total))
                        return false;
                    parsed.has_total = true;
                }

                const std::string currency = field("currency");
                if (!validUsageText(currency, true))
                    return false;
                parsed.currency = currency;

                std::size_t detailCount = 0;
                for (const auto &entry : fields)
                {
                    if (entry.first.rfind("detail.", 0) != 0)
                        continue;
                    if (++detailCount > 64)
                        return false;
                    std::int64_t value = 0;
                    if (!parseNonNegative(entry.second, value))
                        return false;
                    parsed.details[entry.first.substr(7)] = value;
                }

                const auto occurredIt = fields.find("occurred_at_ms");
                if (occurredIt != fields.end())
                {
                    if (!parseNonNegative(occurredIt->second,
                                          parsed.occurred_at_ms))
                        return false;
                }
                else
                {
                    parsed.occurred_at_ms =
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
                }
                usage = std::move(parsed);
                return true;
            }
        }

        AgentResult ProcessAgentRuntime::run(const AgentSpec &spec,
                                             const AgentTask &task,
                                             AgentContext &context)
        {
            ProcessSpec process = spec_;
            auto substitute = [&context](std::string &value)
            {
                const auto replaceAll = [&value](const std::string &token,
                                                 const std::string &replacement)
                {
                    if (token.empty() || replacement.empty())
                        return;
                    std::size_t position = 0;
                    while ((position = value.find(token, position)) != std::string::npos)
                    {
                        value.replace(position, token.size(), replacement);
                        position += replacement.size();
                    }
                };
                replaceAll("{attempt_id}", context.trace.attempt_id);
                replaceAll("{trace_id}", context.trace.trace_id);
                replaceAll("{correlation_id}", context.trace.correlation_id);
            };
            for (std::string &arg : process.args)
                substitute(arg);
            for (std::string &arg : process.cleanup_command)
                substitute(arg);
            for (auto &entry : process.env)
                substitute(entry.second);
            // A per-agent wall limit overrides the runtime default.  Budget is
            // the fallback when the policy leaves wall_seconds unset.
            if (spec.policy.wall_seconds > 0)
                process.timeout_seconds = spec.policy.wall_seconds;
            else if (spec.budget.max_seconds > 0)
                process.timeout_seconds = spec.budget.max_seconds;
            process.env.emplace_back("CAPSULE_AGENT_ID", spec.id);
            process.env.emplace_back("CAPSULE_AGENT_ROLE", spec.role);
            process.env.emplace_back("CAPSULE_AGENT_PROMPT_REF", spec.prompt_ref);
            process.env.emplace_back("CAPSULE_AGENT_GOAL", task.goal);
            process.env.emplace_back("CAPSULE_AGENT_OUTPUT_SCHEMA",
                                     task.output_schema_json);
            process.env.emplace_back("CAPSULE_POLICY_SANDBOX", spec.policy.sandbox);
            process.env.emplace_back("CAPSULE_POLICY_NETWORK", spec.policy.network);
            process.env.emplace_back("CAPSULE_POLICY_MAX_TURNS",
                                     std::to_string(spec.policy.max_turns));
            process.env.emplace_back("CAPSULE_POLICY_WALL_SECONDS",
                                     std::to_string(spec.policy.wall_seconds));
            process.env.emplace_back("CAPSULE_POLICY_MAX_CHILDREN",
                                     std::to_string(spec.policy.max_children));
            process.env.emplace_back("CAPSULE_POLICY_MAX_DEPTH",
                                     std::to_string(spec.policy.max_depth));
            std::string tools;
            for (const auto &tool : spec.policy.tools)
            {
                if (!tools.empty())
                    tools += ",";
                tools += tool;
            }
            process.env.emplace_back("CAPSULE_POLICY_TOOLS", tools);

            const std::string usageDirectory = trustUsageSidecar_
                ? createUsageDir() : std::string();
            const std::string usagePath = usageDirectory.empty()
                ? std::string() : usageDirectory + "/usage.v1";
            if (trustUsageSidecar_ && !usagePath.empty())
            {
                process.env.emplace_back("CAPSULE_USAGE_PATH", usagePath);
                process.env.emplace_back("CAPSULE_ATTEMPT_ID",
                                         context.trace.attempt_id);
            }

            const std::string payload =
                task.input_json.empty() ? "{}" : task.input_json;
            const ProcessOutcome outcome = runProcess(
                process, payload,
                [&context]() { return context.isCancelled(); });

            Usage sidecarUsage;
            bool sidecarValid = false;
            if (trustUsageSidecar_ && !usagePath.empty())
            {
                sidecarValid = readUsageSidecar(
                    usagePath, context.trace.attempt_id, context.trace,
                    sidecarUsage);
                removeUsageDir(usageDirectory, usagePath);
            }

            AgentResult result;
            if (sidecarValid)
                result.usage = sidecarUsage;
            result.usage_json =
                "{\"exit_code\":" + std::to_string(outcome.exit_code) + "}";
            result.cleanup_pending = outcome.cleanup_pending;
            if (outcome.cleanup_pending && !process.cleanup_command.empty())
            {
                std::string command;
                for (const auto &argument : process.cleanup_command)
                {
                    if (!command.empty())
                        command += ' ';
                    command += argument;
                }
                result.error = "cleanup_pending: " + command;
                if (outcome.cancelled)
                    result.error += " (cancelled)";
                return result;
            }
            if (outcome.cancelled)
            {
                result.error = "agent cancelled";
                return result;
            }
            if (!outcome.ok)
            {
                result.error =
                    outcome.error.empty() ? "agent process failed"
                                          : outcome.error;
                if (outcome.cleanup_pending)
                    result.error = "cleanup_pending";
                return result;
            }
            result.ok = true;
            result.output_json = outcome.output;
            return result;
        }
    }
}
