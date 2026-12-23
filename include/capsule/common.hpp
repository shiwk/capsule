#ifndef CAPSULE_COMMON_HPP
#define CAPSULE_COMMON_HPP

#include <atomic>
#include <chrono>
#include <cstdint>
#include <sstream>
#include <string>

namespace capsule
{
    namespace sdk
    {
        using AgentId = std::string;

        inline std::string makeId(const std::string &prefix)
        {
            static std::atomic<std::uint64_t> sequence{0};
            const auto now = std::chrono::duration_cast<std::chrono::microseconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
            std::ostringstream out;
            out << prefix << ":" << now << ":" << ++sequence;
            return out.str();
        }

        struct TraceContext
        {
            std::string trace_id;
            std::string span_id;
            std::string correlation_id;
            // Stable per-attempt identity used to name containers/directories.
            std::string attempt_id;
        };

        // Adapters that only receive a local metering number must derive a
        // stable, distinguishable event id from the attempt trace before
        // reporting it as a metering source event.
        inline std::string scopedUsageEventId(const TraceContext &trace,
                                              const std::string &localId)
        {
            const std::string attempt = trace.attempt_id.empty()
                ? trace.trace_id : trace.attempt_id;
            if (trace.trace_id.empty() || trace.trace_id == attempt)
                return attempt + "/" + localId;
            return trace.trace_id + "/" + attempt + "/" + localId;
        }
    }
}

#endif