#pragma once

#include "executor/local.hpp"

namespace buildflow {

void run_worker(int fd, const LocalExecutor& executor);

}  // namespace buildflow
