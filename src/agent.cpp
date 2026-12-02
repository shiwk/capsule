#include "capsule/agent.hpp"

#include <utility>

namespace capsule
{
    namespace sdk
    {
        bool ToolRegistry::add(std::shared_ptr<Tool> tool)
        {
            if (!tool)
                return false;
            const ToolSpec spec = tool->spec();
            if (spec.name.empty())
                return false;
            tools_[spec.name] = std::move(tool);
            return true;
        }

        std::shared_ptr<Tool> ToolRegistry::get(const std::string &name) const
        {
            auto it = tools_.find(name);
            if (it == tools_.end())
                return std::shared_ptr<Tool>();
            return it->second;
        }

        std::vector<ToolSpec> ToolRegistry::list() const
        {
            std::vector<ToolSpec> specs;
            specs.reserve(tools_.size());
            for (const auto &entry : tools_)
                specs.push_back(entry.second->spec());
            return specs;
        }

        FakeAgentRuntime::FakeAgentRuntime(std::string output, bool ok)
            : output_(std::move(output)), ok_(ok)
        {
        }

        AgentResult FakeAgentRuntime::run(const AgentSpec &, const AgentTask &,
                                          AgentContext &)
        {
            AgentResult result;
            result.ok = ok_;
            if (ok_)
            {
                result.output_json = output_;
                result.usage_json = "{\"steps\":0}";
            }
            else
            {
                result.error = "fake agent failure";
            }
            return result;
        }
    }
}