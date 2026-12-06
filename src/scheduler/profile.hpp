#pragma once

#include "graph/task_graph.hpp"

#include <cstdint>
#include <iosfwd>

namespace buildflow {

void print_profile(std::ostream& out, const TaskGraph& graph,
                   const std::vector<std::uint64_t>& elapsed_us);
std::vector<std::uint64_t> read_profile(const std::filesystem::path& file, const TaskGraph& graph);

}  // namespace buildflow
