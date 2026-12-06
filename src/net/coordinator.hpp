#pragma once

#include "executor/local.hpp"

namespace buildflow {

void run_with_workers(const TaskGraph& graph, std::size_t workers, const LocalExecutor& local,
                      std::vector<TaskResult>& results);

}  // namespace buildflow
