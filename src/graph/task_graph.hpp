#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace buildflow {

using TaskId = std::size_t;

enum class TaskKind { Compile, Link };

struct Task {
    TaskKind kind = TaskKind::Compile;
    std::filesystem::path directory;
    std::vector<std::string> arguments;
    std::vector<std::filesystem::path> inputs;
    std::filesystem::path output;
    std::vector<TaskId> predecessors;
    // Set when the input command requests an externally visible GCC depfile.
    std::filesystem::path depfile;
};

// A task ID is its index in the original task list. Scheduling state stays outside the graph.
class TaskGraph {
public:
    explicit TaskGraph(std::vector<Task> tasks);

    [[nodiscard]] const std::vector<Task>& tasks() const noexcept { return tasks_; }
    [[nodiscard]] const std::vector<TaskId>& successors(TaskId id) const;
    [[nodiscard]] const std::vector<TaskId>& topological_order() const noexcept {
        return topological_order_;
    }

private:
    std::vector<Task> tasks_;
    std::vector<std::vector<TaskId>> successors_;
    std::vector<TaskId> topological_order_;
};

}  // namespace buildflow
