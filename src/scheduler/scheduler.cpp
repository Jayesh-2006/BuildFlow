#include "scheduler/scheduler.hpp"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <exception>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace buildflow {
namespace {

void run_workers(const TaskGraph& graph, std::size_t jobs, const std::vector<std::uint64_t>& ranks,
                 const std::function<void(TaskId)>& execute) {
    if (jobs == 0) throw std::invalid_argument("jobs must be positive");
    std::deque<TaskId> ready;
    const auto lower_priority = [&](TaskId a, TaskId b) {
        if (ranks[a] == ranks[b]) return a > b;
        return ranks[a] < ranks[b];
    };
    const auto enqueue = [&](TaskId id) {
        ready.push_back(id);
        if (!ranks.empty()) std::push_heap(ready.begin(), ready.end(), lower_priority);
    };
    const auto claim = [&] {
        const TaskId id = ready.front();
        if (ranks.empty()) {
            ready.pop_front();
        } else {
            std::pop_heap(ready.begin(), ready.end(), lower_priority);
            ready.pop_back();
        }
        return id;
    };
    std::vector<std::size_t> pending;
    for (const auto& task : graph.tasks()) {
        if (task.predecessors.empty()) enqueue(pending.size());
        pending.push_back(task.predecessors.size());
    }

    std::mutex mutex;
    std::condition_variable changed;
    std::size_t completed = 0;
    std::exception_ptr failure;
    const auto work = [&] {
        std::unique_lock lock(mutex);
        try {
            for (;;) {
                changed.wait(lock, [&] { return failure || completed == pending.size() || !ready.empty(); });
                if (failure || completed == pending.size()) return;
                const TaskId id = claim();
                lock.unlock();
                execute(id);
                lock.lock();
                ++completed;
                for (const auto next : graph.successors(id)) {
                    if (--pending[next] == 0) enqueue(next);
                }
                changed.notify_all();
            }
        } catch (...) {
            if (!lock.owns_lock()) lock.lock();
            if (!failure) failure = std::current_exception();
            changed.notify_all();
        }
    };
    std::vector<std::jthread> workers;
    const auto count = std::min(jobs, pending.size());
    workers.reserve(count);
    try {
        for (std::size_t i = 0; i < count; ++i) workers.emplace_back(work);
    } catch (...) {
        std::lock_guard lock(mutex);
        if (!failure) failure = std::current_exception();
        changed.notify_all();
    }
    for (auto& worker : workers) worker.join();
    if (failure) std::rethrow_exception(failure);
}

}  // namespace

void run_fifo(const TaskGraph& graph, std::size_t jobs, const std::function<void(TaskId)>& execute) {
    run_workers(graph, jobs, {}, execute);
}

void run_critical_path(const TaskGraph& graph, std::size_t jobs,
                       const std::vector<std::uint64_t>& estimated_us,
                       const std::function<void(TaskId)>& execute) {
    if (estimated_us.size() != graph.tasks().size())
        throw std::invalid_argument("expected a duration for each task");
    auto ranks = estimated_us;
    const auto& order = graph.topological_order();
    // Visiting children first means their full remaining path is already known.
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        const TaskId id = *it;
        std::uint64_t longest = 0;
        for (const auto next : graph.successors(id)) longest = std::max(longest, ranks[next]);
        if (longest > std::numeric_limits<std::uint64_t>::max() - ranks[id])
            throw std::invalid_argument("critical path duration exceeds supported range");
        ranks[id] += longest;
    }
    run_workers(graph, jobs, ranks, execute);
}

}  // namespace buildflow
