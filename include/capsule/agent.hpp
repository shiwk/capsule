#ifndef CAPSULE_AGENT_HPP
#define CAPSULE_AGENT_HPP

#include "capsule/common.hpp"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace capsule
{
    namespace sdk
    {
        struct Budget
        {
            int max_steps = 16;
            int max_tool_calls = 32;
            int max_tokens = 0;
            int max_seconds = 300;
        };

        struct Policy
        {
            std::string sandbox = "workspace-write";
            std::string network = "none";
            std::vector<std::string> tools;
            int max_turns = 0;
            int wall_seconds = 0;
            int max_children = 0;
            int max_depth = 0;
        };

        struct AgentSpec
        {
            AgentId id;
            std::string role;
            std::string task_type = "agent";
            std::string prompt_ref;
            Policy policy;
            std::vector<std::string> tools;
            Budget budget;
        };

        struct AgentTask
        {
            std::string goal;
            std::string input_json;
            std::string output_schema_json;
        };

        // Trusted metering attached by the execution runtime, outside the
        // business output. Runtimes without reliable evidence leave present
        // false instead of inventing counts from process output.
        struct Usage
        {
            bool present = false;
            std::string source;
            std::string event_id;
            std::string model;
            std::string unit;
            std::string measure = "measured";
            bool has_total = false;
            std::int64_t total = 0;
            std::map<std::string, std::int64_t> details;
            std::int64_t occurred_at_ms = 0;
            std::string currency;
        };

        struct AgentResult
        {
            bool ok = false;
            std::string output_json;
            std::string error;
            std::string usage_json;
            // True when the runtime could not confirm release of resources.
            bool cleanup_pending = false;
            // Appended after the original fields to preserve aggregate
            // initialization compatibility of existing callers.
            Usage usage;
        };

        struct ToolSpec
        {
            std::string name;
            std::string description;
            std::string input_schema_json;
        };

        struct ToolCall
        {
            std::string name;
            std::string arguments_json;
        };

        struct ToolResult
        {
            bool ok = false;
            std::string output_json;
            std::string error;
        };

        class Tool
        {
        public:
            virtual ~Tool() = default;
            virtual ToolSpec spec() const = 0;
            virtual ToolResult invoke(const ToolCall &call) = 0;
        };

        class ToolRegistry
        {
        public:
            bool add(std::shared_ptr<Tool> tool);
            std::shared_ptr<Tool> get(const std::string &name) const;
            std::vector<ToolSpec> list() const;

        private:
            std::map<std::string, std::shared_ptr<Tool>> tools_;
        };

        struct AgentContext
        {
            ToolRegistry &tools;
            Budget &budget;
            TraceContext &trace;
            std::function<bool()> cancelled;

            bool isCancelled() const
            {
                return cancelled && cancelled();
            }
        };

        class AgentRuntime
        {
        public:
            virtual ~AgentRuntime() = default;
            virtual AgentResult run(const AgentSpec &spec,
                                    const AgentTask &task,
                                    AgentContext &context) = 0;
        };

        class FakeAgentRuntime : public AgentRuntime
        {
        public:
            explicit FakeAgentRuntime(std::string output = "{}",
                                      bool ok = true);

            AgentResult run(const AgentSpec &spec,
                            const AgentTask &task,
                            AgentContext &context) override;

        private:
            std::string output_;
            bool ok_;
        };
    }
}

#endif