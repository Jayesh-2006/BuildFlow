#include "cache/gcc_probe.hpp"

#include <istream>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace buildflow {
namespace fs = std::filesystem;
namespace {

bool ordinary_switch(std::string_view arg) {
    static const std::set<std::string_view> switches{
        "-O0", "-O1", "-O2", "-O3", "-Os", "-Wall", "-Wextra", "-Wpedantic", "-Wconversion",
        "-Werror", "-Werror=implicit-function-declaration", "-Werror=incompatible-pointer-types",
        "-Werror=int-conversion", "-Werror=return-type", "-Werror=uninitialized", "-Werror=vla",
        "-fno-asynchronous-unwind-tables", "-fPIC", "-fPIE", "-pthread"
    };
    static const std::set<std::string_view> standards{
        "c99", "c11", "c17", "c2x", "c23", "gnu99", "gnu11", "gnu17", "gnu2x", "gnu23",
        "c++11", "c++14", "c++17", "c++20", "c++23", "gnu++11", "gnu++14", "gnu++17", "gnu++20", "gnu++23"
    };
    return switches.contains(arg) || (arg.starts_with("-std=") && standards.contains(arg.substr(5)));
}

bool source_suffix(const fs::path& path) {
    static const std::set<fs::path> supported{".c", ".cc", ".cpp", ".cxx", ".C"};
    return supported.contains(path.extension());
}

}  // namespace

GccProbePlan plan_gcc_probe(const Task& task, const fs::path& scratch) {
    if (!scratch.is_absolute()) throw std::invalid_argument("probe scratch path must be absolute");
    if (task.kind != TaskKind::Compile || task.inputs.size() != 1 || task.arguments.empty())
        return {{}, "requires one compile input"};
    if (!task.depfile.empty()) return {{}, "compile writes a public dependency file"};
    for (const auto& arg : task.arguments)
        if (arg.starts_with('@') || arg.find('\0') != arg.npos) return {{}, "indirect or invalid argument"};
    const auto driver = fs::path(task.arguments.front()).filename();
    if (driver != "cc" && driver != "c++" && driver != "gcc" && driver != "g++")
        return {{}, "requires a direct GCC driver"};

    std::vector<std::string> args{task.arguments.front()};
    bool saw_compile = false, saw_output = false, saw_source = false;
    for (std::size_t i = 1; i < task.arguments.size(); ++i) {
        const std::string_view arg = task.arguments[i];
        if (arg == "-c") {
            if (saw_compile) return {{}, "duplicate compile switch"};
            saw_compile = true;
        } else if (arg == "-o") {
            if (saw_output || ++i == task.arguments.size() || task.arguments[i].empty() ||
                task.arguments[i] == "-" || task.arguments[i] != task.output.native())
                return {{}, "unexpected object output"};
            saw_output = true;
        } else if (arg == "-I" || arg == "-D" || arg == "-U" || arg == "-isystem" || arg == "-iquote") {
            if (++i == task.arguments.size() || task.arguments[i].empty() || task.arguments[i].starts_with('-'))
                return {{}, "missing or ambiguous option value"};
            args.emplace_back(arg);
            args.push_back(task.arguments[i]);
        } else if (arg.starts_with("-I") || arg.starts_with("-D") || arg.starts_with("-U") || ordinary_switch(arg)) {
            args.emplace_back(arg);
        } else if (!arg.empty() && !arg.starts_with('-') && source_suffix(arg) &&
                   task.directory / arg == task.directory / task.inputs.front() && !saw_source) {
            args.emplace_back(arg);
            saw_source = true;
        } else {
            return {{}, "argument outside the reviewed GCC subset: " + std::string(arg)};
        }
    }
    if (!saw_compile || !saw_output || !saw_source) return {{}, "incomplete compile command"};
    args.insert(args.end(), {"-E", "-MD", "-MF", (scratch / "inputs.d").string(), "-MT", "buildflow_input",
                             "-fpch-preprocess", "-Wsystem-headers", "-Werror=date-time", "-o",
                             (scratch / "unit.i").string()});
    return {std::move(args), {}};
}

std::string gcc_preprocessor_bypass(std::istream& preprocessed) {
    std::string line;
    while (std::getline(preprocessed, line)) {
        const auto first = line.find_first_not_of(" \t");
        if (first == line.npos || line[first] != '#') continue;
        const auto directive = line.find_first_not_of(" \t", first + 1);
        if (directive != line.npos && line.compare(directive, 6, "pragma") == 0) {
            if (line.find("pch_preprocess", directive) != line.npos) return "GCC used a precompiled header";
            // These exact warning controls cannot disable the clock-macro check or introduce inputs.
            static const std::set<std::string_view> safe{
                "pragma GCC diagnostic push", "pragma GCC diagnostic pop",
                "pragma GCC diagnostic ignored \"-Wpedantic\"", "pragma GCC diagnostic ignored \"-Wcast-qual\"",
                "pragma GCC diagnostic ignored \"-Wunused-function\"", "pragma GCC diagnostic ignored \"-Wunused-parameter\"",
                "pragma GCC diagnostic ignored \"-Wunused-label\"", "pragma GCC diagnostic ignored \"-Wunused-macros\"",
                "pragma GCC diagnostic ignored \"-Wunused-variable\""
            };
            if (safe.contains(std::string_view(line).substr(directive))) continue;
            return "preprocessor emitted a pragma outside the reviewed subset";
        }
    }
    if (preprocessed.bad() || !preprocessed.eof()) return "preprocessor output could not be read";
    return {};
}

}  // namespace buildflow
