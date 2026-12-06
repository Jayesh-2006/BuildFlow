#include "cache/compile_key.hpp"
#include "cache/sha256.hpp"

#include <algorithm>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>

namespace buildflow {
namespace fs = std::filesystem;
namespace {

std::string hex_digest(std::istream& input) {
    const auto digest = copy_and_hash(input, nullptr);
    if (!digest) throw std::runtime_error("could not read compile-key evidence");
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(digest->size() * 2);
    for (const auto byte : *digest) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

std::string hash_file(const fs::path& path) {
    if (!fs::is_regular_file(path)) throw std::runtime_error("expected a regular file: " + path.string());
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open " + path.string());
    return hex_digest(input);
}

// Frame each field with its byte length so that argument and list boundaries survive hashing.
std::string hash_fields(const std::vector<std::string>& fields) {
    std::stringstream stream;
    for (const auto& field : fields) {
        stream << std::to_string(field.size()) << ':';
        stream.write(field.data(), field.size());
    }
    if (!stream) throw std::runtime_error("cannot encode compile-key fields");
    return hex_digest(stream);
}

void append_file(std::vector<std::string>& fields, const fs::path& path) {
    if (!path.is_absolute()) throw std::invalid_argument("expected an absolute input path");
    fields.push_back(path.native());
    fields.push_back(fs::canonical(path).native());
    fields.push_back(hash_file(path));
}

std::string environment_hash(std::vector<std::string> entries) {
    std::sort(entries.begin(), entries.end());
    std::set<std::string> names;
    for (const auto& entry : entries) {
        const auto equal = entry.find('=');
        if (equal == 0 || equal == std::string::npos || !names.insert(entry.substr(0, equal)).second)
            throw std::invalid_argument("malformed or duplicate environment entry");
    }
    return hash_fields(entries);
}

}  // namespace

std::string fingerprint_toolchain(const GccToolchain& tools) {
    if (tools.version.empty() || tools.target.empty() || tools.target_options.empty() || tools.specs.empty() ||
        tools.resources.empty())
        throw std::invalid_argument("missing GCC toolchain evidence");
    std::vector<std::string> fields{"buildflow-gcc-v1", tools.version, tools.target, tools.target_options, tools.specs};
    append_file(fields, tools.driver);
    append_file(fields, tools.frontend);
    append_file(fields, tools.assembler);
    const std::set<fs::path> resources(tools.resources.begin(), tools.resources.end());
    for (const auto& resource : resources) append_file(fields, resource);
    return hash_fields(fields);
}

CompileFingerprint fingerprint_compile(const Task& task, const std::vector<std::string>& environment,
                                      const std::string& toolchain, const fs::path& preprocessed,
                                      const std::vector<fs::path>& dependencies, const std::string& probe_diagnostics) {
    if (task.kind != TaskKind::Compile || task.arguments.empty() || task.inputs.size() != 1 ||
        !task.directory.is_absolute() || task.output.empty())
        throw std::invalid_argument("expected a configured single-source compile");
    if (toolchain.size() != 64 || toolchain.find_first_not_of("0123456789abcdef") != std::string::npos)
        throw std::invalid_argument("invalid toolchain fingerprint");

    const auto source = task.directory / task.inputs.front();
    std::vector<std::string> command{task.directory.native(), fs::canonical(task.directory).native(),
                                     source.native(), (task.directory / task.output).native()};
    command.insert(command.end(), task.arguments.begin(), task.arguments.end());

    std::set<fs::path> files;
    for (const auto& path : dependencies) files.insert(task.directory / path);
    const auto actual_source = fs::canonical(source);
    bool saw_source = false;
    std::vector<std::string> inputs;
    for (const auto& path : files) {
        if (fs::canonical(path) == actual_source) saw_source = true;
        append_file(inputs, path);
    }
    if (!saw_source) throw std::invalid_argument("GCC dependencies omit the source file");

    CompileFingerprint result;
    result.command = hash_fields(command);
    result.environment = environment_hash(environment);
    result.toolchain = toolchain;
    result.preprocessed = hash_fields({hash_file(preprocessed), probe_diagnostics});
    result.inputs = hash_fields(inputs);
    result.key = hash_fields({"buildflow-compile-v2", result.command, result.environment, result.toolchain,
                              result.preprocessed, result.inputs});
    return result;
}

}  // namespace buildflow
