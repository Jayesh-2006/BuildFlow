#pragma once

#include "graph/task_graph.hpp"

#include <iosfwd>

namespace buildflow {

struct GccProbePlan {
    std::vector<std::string> arguments;
    std::string bypass_reason;
};

// Plans a read of compiler inputs. The caller must verify the actual GCC toolchain
// and environment before invoking it and supply a private absolute scratch directory.
GccProbePlan plan_gcc_probe(const Task& task, const std::filesystem::path& scratch);

// Inspect a successful probe's output for compiler directives outside this subset.
std::string gcc_preprocessor_bypass(std::istream& preprocessed);

}  // namespace buildflow
