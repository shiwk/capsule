#include "capsule/process_agent_runtime.hpp"

namespace capsule
{
    namespace sdk
    {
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

            const std::string payload =
                task.input_json.empty() ? "{}" : task.input_json;
            const ProcessOutcome outcome = runProcess(
                process, payload,
                [&context]() { return context.isCancelled(); });

            AgentResult result;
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