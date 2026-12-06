#pragma once

#include "graph/task_graph.hpp"

namespace buildflow {

struct TaskResult {
    std::vector<std::filesystem::path> dependencies;
    std::string diagnostics;
    std::string cache_reason;
    bool reused = false;
};

std::string launch(const std::filesystem::path& directory, std::vector<std::string> args,
                   const std::filesystem::path& log);

class LocalExecutor {
public:
    LocalExecutor();
    ~LocalExecutor();
    LocalExecutor(const LocalExecutor&) = delete;
    LocalExecutor& operator=(const LocalExecutor&) = delete;

    TaskResult run(TaskId id, const Task& task, bool audit_assembler = false) const;
    const std::filesystem::path& scratch() const { return scratch_; }
private:
    std::filesystem::path scratch_;
};

}  // namespace buildflow
