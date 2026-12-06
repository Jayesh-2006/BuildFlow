#pragma once
#include "cache/object_store.hpp"
#include "executor/local.hpp"

#include <map>
#include <mutex>

namespace buildflow {

class LocalCache {
public:
    explicit LocalCache(const std::filesystem::path& root);
    void check_build_paths(const TaskGraph& graph) const;
    TaskResult run(const LocalExecutor& executor, TaskId id, const Task& task);

private:
    std::string toolchain(const Task& task, const std::filesystem::path& work);
    std::filesystem::path root_;
    ObjectStore objects_;
    std::vector<std::string> environment_;
    std::string environment_bypass_;
    std::mutex mutex_;
    std::map<std::pair<std::filesystem::path, bool>, std::string> tools_;
};

}  // namespace buildflow
