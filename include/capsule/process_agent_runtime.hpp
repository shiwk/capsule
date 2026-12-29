#ifndef CAPSULE_PROCESS_AGENT_RUNTIME_HPP
#define CAPSULE_PROCESS_AGENT_RUNTIME_HPP

#include "capsule/agent.hpp"
#include "capsule/process_runner.hpp"

#include <string>
#include <utility>

namespace capsule
{
    namespace sdk
    {
        /**
         * Agent runtime that delegates one bounded run to an external process.
         *
         * Contract:
         *   stdin  : task.input_json (or "{}")
         *   stdout : AgentResult.output_json
         *   env    : CAPSULE_AGENT_ID / ROLE / GOAL / OUTPUT_SCHEMA
         *
         * The runtime never retries by itself; the surrounding task owns
         * retries, budgets and validation.
         */
        class ProcessAgentRuntime : public AgentRuntime
        {
        public:
            // Trusted metering is off by default.  Only a host that explicitly
            // selects a trusted adapter may opt in; job fields, model output
            // and environment variables cannot enable it.
            explicit ProcessAgentRuntime(ProcessSpec spec,
                                         bool trustUsageSidecar = false)
                : spec_(std::move(spec))
                , trustUsageSidecar_(trustUsageSidecar)
            {
            }

            AgentResult run(const AgentSpec &spec,
                            const AgentTask &task,
                            AgentContext &context) override;

        private:
            ProcessSpec spec_;
            bool trustUsageSidecar_ = false;
        };
    }
}

#endif