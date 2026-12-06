#pragma once

#include "graph/task_graph.hpp"

namespace buildflow {

// Supplied by a collector for a trusted GCC installation. Resource paths include
// the actual runtime loader, libraries and any external specs used by these tools.
struct GccToolchain {
    std::filesystem::path driver;
    std::filesystem::path frontend;
    std::filesystem::path assembler;
    std::string version;
    std::string target;
    std::string target_options;
    std::string specs;
    std::vector<std::filesystem::path> resources;
};

std::string fingerprint_toolchain(const GccToolchain& tools);

// Component digests allow a later --explain comparison without storing environment values.
struct CompileFingerprint {
    std::string key;
    std::string command;
    std::string environment;
    std::string toolchain;
    std::string preprocessed;
    std::string inputs;
};

// Fingerprints observed evidence. Eligibility for a cache hit is a separate decision.
// dependencies must come from a fresh GCC scan including system headers.
CompileFingerprint fingerprint_compile(const Task& task, const std::vector<std::string>& environment,
                                     const std::string& toolchain, const std::filesystem::path& preprocessed,
                                     const std::vector<std::filesystem::path>& dependencies,
                                     const std::string& probe_diagnostics = {});

}  // namespace buildflow
