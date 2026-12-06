#pragma once

#include "graph/task_graph.hpp"

#include <cstdint>
#include <functional>

namespace buildflow {

// execute returns on success and throws on failure. The first observed error is rethrown after joining.
void run_fifo(const TaskGraph& graph, std::size_t jobs,
              const std::function<void(TaskId)>& execute);

void run_critical_path(const TaskGraph& graph, std::size_t jobs,
                       const std::vector<std::uint64_t>& estimated_us,
                       const std::function<void(TaskId)>& execute);

}  // namespace buildflow
