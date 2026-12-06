#include "graph/task_graph.hpp"

#include <algorithm>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace buildflow {
namespace {

std::string describe_cycle(const std::vector<Task>& tasks,
                           const std::vector<std::size_t>& remaining) {
    const TaskId unseen = tasks.size();
    std::vector<std::size_t> position(tasks.size(), unseen);
    std::vector<TaskId> trail;
    const auto is_blocked = [&](TaskId id) { return remaining[id] != 0; };

    TaskId current = 0;
    while (!is_blocked(current)) {
        ++current;
    }

    // Each blocked task has another blocked predecessor. Following them must revisit a task.
    while (position[current] == unseen) {
        position[current] = trail.size();
        trail.push_back(current);
        const auto& predecessors = tasks[current].predecessors;
        current = *std::find_if(predecessors.begin(), predecessors.end(), is_blocked);
    }

    std::ostringstream message;
    message << "dependency cycle: " << tasks[current].output.string();
    for (std::size_t index = trail.size(); index > position[current]; --index) {
        message << " -> " << tasks[trail[index - 1]].output.string();
    }
    return message.str();
}

}  // namespace

TaskGraph::TaskGraph(std::vector<Task> tasks)
    : tasks_(std::move(tasks)), successors_(tasks_.size()) {
    std::unordered_map<std::filesystem::path, TaskId> producers;
    std::vector<std::size_t> remaining(tasks_.size());
    topological_order_.reserve(tasks_.size());

    for (TaskId id = 0; id < tasks_.size(); ++id) {
        const auto& task = tasks_[id];
        if (task.output.empty()) {
            throw std::invalid_argument("task " + std::to_string(id) + " has no output");
        }
        const auto output = (task.directory / task.output).lexically_normal();
        if (!producers.emplace(output, id).second) {
            throw std::invalid_argument("multiple tasks produce " + output.string());
        }

        remaining[id] = task.predecessors.size();
        if (remaining[id] == 0) {
            topological_order_.push_back(id);
        }
        for (const auto predecessor : task.predecessors) {
            if (predecessor >= tasks_.size()) {
                throw std::invalid_argument("invalid predecessor " + std::to_string(predecessor) +
                                            " for " + output.string());
            }
            auto& dependents = successors_[predecessor];
            if (!dependents.empty() && dependents.back() == id) {
                throw std::invalid_argument("duplicate predecessor " + std::to_string(predecessor) +
                                            " for " + output.string());
            }
            dependents.push_back(id);
        }
    }

    // The unvisited suffix of the order doubles as the FIFO of newly unblocked tasks.
    for (std::size_t next = 0; next < topological_order_.size(); ++next) {
        for (const auto successor : successors_[topological_order_[next]]) {
            if (--remaining[successor] == 0) {
                topological_order_.push_back(successor);
            }
        }
    }
    if (topological_order_.size() != tasks_.size()) {
        throw std::invalid_argument(describe_cycle(tasks_, remaining));
    }
}

const std::vector<TaskId>& TaskGraph::successors(TaskId id) const {
    return successors_.at(id);
}

}  // namespace buildflow
