#include "net/attempts.hpp"

#include <set>
#include <stdexcept>
#include <utility>

namespace buildflow {

Attempts::Attempts(std::uint64_t build, std::vector<TaskId> ready, WorkerClock::duration timeout)
    : build_(build), timeout_(timeout), ready_(ready.begin(), ready.end()), remaining_(ready.size()) {
    if (timeout <= WorkerClock::duration::zero()) throw std::invalid_argument("heartbeat timeout must be positive");
    if (std::set<TaskId>(ready.begin(), ready.end()).size() != ready.size())
        throw std::invalid_argument("duplicate compile task");
}

WorkerId Attempts::connect(WorkerClock::time_point now) {
    expire(now);
    if (done() || !failure_.empty()) throw std::logic_error("build already finished");
    const auto id = ++next_worker_;
    workers_.emplace(id, Worker{now, {}});
    return id;
}

void Attempts::disconnect(WorkerId id) {
    auto it = workers_.find(id);
    if (it == workers_.end()) return;
    if (it->second.active) ready_.push_front(it->second.active->task);
    workers_.erase(it);
    if (workers_.empty() && remaining_ && failure_.empty()) failure_ = "all workers lost";
}

void Attempts::expire(WorkerClock::time_point now) {
    for (auto it = workers_.begin(); it != workers_.end();) {
        auto current = it++;
        if (now - current->second.last_seen >= timeout_) disconnect(current->first);
    }
}

bool Attempts::heartbeat(WorkerId id, WorkerClock::time_point now) {
    expire(now);
    auto it = workers_.find(id);
    if (it == workers_.end() || !failure_.empty() || done()) return false;
    it->second.last_seen = now;
    return true;
}

std::optional<Assignment> Attempts::pull(WorkerId id, WorkerClock::time_point now) {
    if (!heartbeat(id, now) || ready_.empty()) return {};
    auto& worker = workers_.at(id);
    if (worker.active) return {};
    worker.active = Assignment{build_, ready_.front(), ++next_attempt_};
    ready_.pop_front();
    return worker.active;
}

bool Attempts::owns(WorkerId id, Assignment job, WorkerClock::time_point now) {
    expire(now);
    auto it = workers_.find(id);
    return failure_.empty() && it != workers_.end() && it->second.active == job;
}

bool Attempts::progress(WorkerId id, Assignment job, WorkerClock::time_point now) {
    if (!owns(id, job, now)) return false;
    workers_.at(id).last_seen = now;
    return true;
}

bool Attempts::success(WorkerId id, Assignment job, WorkerClock::time_point now,
                       const std::function<void()>& publish) {
    if (!owns(id, job, now)) return false;
    try {
        publish();
    } catch (...) {
        failure_ = "could not publish compile result";
        throw;
    }
    workers_.at(id) = Worker{now, {}};
    --remaining_;
    return true;
}

bool Attempts::compile_failure(WorkerId id, Assignment job, WorkerClock::time_point now,
                               std::string diagnostic) {
    if (!owns(id, job, now)) return false;
    failure_ = diagnostic.empty() ? "worker compile failed" : std::move(diagnostic);
    return true;
}

}  // namespace buildflow
