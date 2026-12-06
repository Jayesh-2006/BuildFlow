#pragma once

#include "graph/task_graph.hpp"

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace buildflow {

using WorkerId = std::uint64_t;
using WorkerClock = std::chrono::steady_clock;

struct Assignment {
    std::uint64_t build;
    TaskId task;
    std::uint64_t attempt;
    bool operator==(const Assignment&) const = default;
};

// One coordinator event loop calls this object. All timestamps come from its clock.
class Attempts {
public:
    Attempts(std::uint64_t build, std::vector<TaskId> ready, WorkerClock::duration timeout);
    WorkerId connect(WorkerClock::time_point now);
    bool heartbeat(WorkerId worker, WorkerClock::time_point now);
    bool progress(WorkerId worker, Assignment job, WorkerClock::time_point now);
    std::optional<Assignment> pull(WorkerId worker, WorkerClock::time_point now);
    void disconnect(WorkerId worker);
    void expire(WorkerClock::time_point now);
    bool connected(WorkerId worker) const { return workers_.contains(worker); }

    // Invoke publish only for the current owner. A publication failure ends the build.
    bool success(WorkerId worker, Assignment job, WorkerClock::time_point now,
                 const std::function<void()>& publish);
    bool compile_failure(WorkerId worker, Assignment job, WorkerClock::time_point now,
                         std::string diagnostic);
    bool done() const { return remaining_ == 0 && failure_.empty(); }
    const std::string& failure() const { return failure_; }

private:
    struct Worker {
        WorkerClock::time_point last_seen;
        std::optional<Assignment> active;
    };
    bool owns(WorkerId worker, Assignment job, WorkerClock::time_point now);
    std::uint64_t build_;
    WorkerClock::duration timeout_;
    std::deque<TaskId> ready_;
    std::size_t remaining_;
    std::map<WorkerId, Worker> workers_;
    WorkerId next_worker_ = 0;
    std::uint64_t next_attempt_ = 0;
    std::string failure_;
};

}  // namespace buildflow
