#pragma once

#include "graph/task_graph.hpp"

namespace buildflow {

// The link command runs in link_directory. All database entries belong to this one target.
TaskGraph load_build(const std::filesystem::path& database,
                     const std::filesystem::path& link_directory,
                     std::vector<std::string> link_arguments);

}  // namespace buildflow
