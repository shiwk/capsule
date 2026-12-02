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
            process.env.emplace_back("CAPSULE_AGENT_ID", spec.id);
            process.env.emplace_back("CAPSULE_AGENT_ROLE", spec.role);
            process.env.emplace_back("CAPSULE_AGENT_GOAL", task.goal);
            process.env.emplace_back("CAPSULE_AGENT_OUTPUT_SCHEMA",
                                     task.output_schema_json);

            const std::string payload =
                task.input_json.empty() ? "{}" : task.input_json;
            const ProcessOutcome outcome = runProcess(
                process, payload,
                [&context]() { return context.isCancelled(); });

            AgentResult result;
            result.usage_json =
                "{\"exit_code\":" + std::to_string(outcome.exit_code) + "}";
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
                return result;
            }
            result.ok = true;
            result.output_json = outcome.output;
            return result;
        }
    }
}