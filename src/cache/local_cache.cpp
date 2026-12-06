#include "cache/local_cache.hpp"
#include "cache/compile_key.hpp"
#include "cache/gcc_probe.hpp"
#include "cache/sha256.hpp"
#include "scanner/depfile.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unistd.h>

extern char** environ;

namespace buildflow {
namespace fs = std::filesystem;
namespace {

std::string contents(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("missing compiler evidence");
    return {std::istreambuf_iterator<char>(in), {}};
}

fs::path executable(const fs::path& name, const fs::path& cwd) {
    if (name.has_parent_path()) return cwd / name;
    const char* path = std::getenv("PATH");
    if (!path) throw std::runtime_error("PATH unavailable");
    std::istringstream search(path);
    std::string dir;
    while (std::getline(search, dir, ':')) {
        const auto candidate = cwd / dir / name;
        if (::access(candidate.c_str(), X_OK) == 0 && fs::is_regular_file(candidate))
            return candidate;
    }
    throw std::runtime_error("cannot resolve tool");
}

// Read ldd only for the trusted distribution executables. Reject unrecognized records.
void add_libraries(GccToolchain& info, const std::string& listing) {
    std::istringstream lines(listing);
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        std::string name, next;
        fields >> name >> next;
        if (name.starts_with("linux-vdso.") && next.starts_with("(0x")) continue;
        if (next == "=>") fields >> name;
        if (!fs::path(name).is_absolute()) throw std::runtime_error("unresolved toolchain library");
        info.resources.emplace_back(name);
    }
}

std::string state_name(const fs::path& output) {
    std::istringstream in(output.string());
    auto digest = copy_and_hash(in, nullptr).value();
    constexpr char digits[] = "0123456789abcdef";
    std::string name;
    for (auto b : digest) { name += digits[b >> 4]; name += digits[b & 15]; }
    return name;
}

std::string miss_reason(const fs::path& state, const CompileFingerprint& key) {
    std::ifstream in(state);
    std::string cmd, env, tools, inputs, prep;
    if (!(in >> cmd >> env >> tools >> inputs >> prep)) return "first build for this output";
    if (cmd != key.command) return "compile command changed";
    if (env != key.environment) return "compiler environment changed";
    if (tools != key.toolchain) return "toolchain changed";
    if (inputs != key.inputs) return "source or included header changed";
    if (prep != key.preprocessed) return "preprocessed contents changed";
    return "stored object missing or damaged";
}

void remember(const fs::path& state, const CompileFingerprint& key) {
    fs::create_directories(state.parent_path());
    auto temp = (state.parent_path() / ".state-XXXXXX").string();
    const int fd = ::mkstemp(temp.data());
    if (fd < 0) return;
    ::close(fd);
    std::ofstream out(temp);
    out << key.command << '\n' << key.environment << '\n' << key.toolchain << '\n'
        << key.inputs << '\n' << key.preprocessed << '\n';
    out.close();
    std::error_code error;
    if (out) fs::rename(temp, state, error);
    fs::remove(temp, error);
}

}  // namespace

LocalCache::LocalCache(const fs::path& root)
    : root_(fs::weakly_canonical(fs::absolute(root)) / "local-gcc-v2"), objects_(root_) {
    // Other variables can redirect tools, load code, or request compiler side outputs.
    static const std::set<std::string> allowed{
        "PATH","HOME","PWD","OLDPWD","SHLVL","_","USER","LOGNAME","SHELL","TERM","HOSTTYPE","NAME",
        "LANG","LC_ALL","DISPLAY","WAYLAND_DISPLAY","XDG_RUNTIME_DIR","DBUS_SESSION_BUS_ADDRESS",
        "PULSE_SERVER","WSLENV","WSL_DISTRO_NAME","WSL_INTEROP","WSL2_GUI_APPS_ENABLED","CCACHE_DISABLE"
    };
    for (char** p = environ; *p; ++p) {
        environment_.emplace_back(*p);
        const auto& entry = environment_.back();
        const auto pos = entry.find('=');
        const auto name = entry.substr(0,pos);
        if (!allowed.contains(name)) environment_bypass_ = "unreviewed environment variable " + name;
        if (name == "LANG" || name == "LC_ALL") {
            const auto value = entry.substr(pos + 1);
            if (value != "C" && value != "C.UTF-8" && value != "C.utf8" && value != "POSIX")
                environment_bypass_ = "unreviewed compiler locale";
        }
    }
}

std::string LocalCache::toolchain(const Task& task, const fs::path& work) {
    const auto driver = executable(task.arguments.front(),task.directory);
    const bool cpp_driver = fs::equivalent(driver,"/usr/bin/g++");
    if (fs::canonical(driver.parent_path()) != fs::canonical("/usr/bin") ||
        (!cpp_driver && !fs::equivalent(driver,"/usr/bin/gcc")))
        throw std::runtime_error("driver is outside the system GCC toolchain");
    const bool cpp = cpp_driver || task.inputs.front().extension() != ".c";
    const auto group = std::make_pair(driver,cpp);
    std::lock_guard lock(mutex_);
    if (auto it = tools_.find(group); it != tools_.end()) return it->second;
    unsigned n = 0;
    auto query = [&](std::vector<std::string> args) {
        auto value = launch(task.directory, std::move(args), work / ("query-" + std::to_string(++n)));
        while (!value.empty() && value.back() == '\n') value.pop_back();
        return value;
    };
    if (fs::exists("/etc/ld.so.preload") || query({driver,"-print-file-name=specs"}) != "specs")
        throw std::runtime_error("external loader configuration or GCC specs");
    GccToolchain info;
    info.driver = driver;
    info.frontend = query({driver,cpp ? "-print-prog-name=cc1plus" : "-print-prog-name=cc1"});
    info.assembler = query({driver,"-print-prog-name=as"});
    if (!info.frontend.is_absolute() || !info.assembler.is_absolute())
        throw std::runtime_error("toolchain subprogram is outside the reviewed layout");
    if (!fs::equivalent(executable("as", task.directory), info.assembler))
        throw std::runtime_error("assembler search path overrides the system toolchain");
    info.version = query({driver,"--version"});
    info.target = query({driver,"-dumpmachine"});
    info.target_options = query({driver,"-Q","--help=target","-x",cpp ? "c++" : "c","-S","/dev/null","-o","/dev/null"});
    info.specs = query({driver,"-dumpspecs"});
    for (const auto& program : {driver, info.frontend, info.assembler})
        add_libraries(info,query({"/usr/bin/ldd",program}));
    info.resources.emplace_back("/etc/ld.so.cache");
    return tools_.emplace(group,fingerprint_toolchain(info)).first->second;
}

void LocalCache::check_build_paths(const TaskGraph& graph) const {
    const auto check = [&](const fs::path& path) {
        const auto relative = fs::weakly_canonical(path).lexically_relative(root_);
        if (!relative.empty() && *relative.begin() != "..")
            throw std::invalid_argument("build path inside the cache store: " + path.string());
    };
    for (const auto& task : graph.tasks()) {
        check(task.directory / task.output);
        for (const auto& input : task.inputs) check(task.directory / input);
        if (!task.depfile.empty()) check(task.directory / task.depfile);
    }
}

TaskResult LocalCache::run(const LocalExecutor& executor, TaskId id, const Task& task) {
    if (task.kind == TaskKind::Link) return executor.run(id,task);
    const auto ordinary = [&](std::string why) {
        auto result = executor.run(id,task);
        result.cache_reason = std::move(why);
        return result;
    };
    if (!environment_bypass_.empty()) return ordinary(environment_bypass_);
    const auto work = executor.scratch() / ("probe-" + std::to_string(id));
    const auto plan = plan_gcc_probe(task,work);
    if (!plan.bypass_reason.empty()) return ordinary(plan.bypass_reason);
    const auto output = task.directory / task.output;
    // GCC emits a .file basename even for an absolute source. GNU as lists that label in --MD.
    // If the same spelling names a different actual input, its reads cannot be distinguished.
    const auto source_label = task.directory / task.inputs.front().filename();
    const auto state = root_ / "history" / state_name(output);
    CompileFingerprint key;
    std::vector<fs::path> dependencies;
    std::string tools;
    const auto scan = [&](const char* log) {
        const auto diagnostics = launch(task.directory, plan.arguments, work / log);
        std::ifstream stream(work / "unit.i");
        const auto reason = gcc_preprocessor_bypass(stream);
        if (!reason.empty()) throw std::runtime_error(reason);
        dependencies = parse_depfile(contents(work / "inputs.d"),task.directory);
        return fingerprint_compile(task, environment_, tools, work / "unit.i", dependencies, diagnostics);
    };

    std::string reason;
    try {
        if (source_label != task.inputs.front() && fs::symlink_status(source_label).type() != fs::file_type::not_found)
            throw std::runtime_error("assembler source label collides with a local file");
        if (fs::is_symlink(output) || (fs::exists(output) && (!fs::is_regular_file(output) ||
            fs::hard_link_count(output) != 1 || ::access(output.c_str(), W_OK) != 0)))
            throw std::runtime_error("output requires ordinary compiler file handling");
        fs::create_directory(work);
        tools = toolchain(task,work);
        key = scan("before.log");
        if (objects_.restore(key.key,output)) {
            remember(state,key);
            return {dependencies, {}, "compile inputs match verified object", true};
        }
        reason = miss_reason(state,key);
    } catch (const std::exception& e) {
        return ordinary(std::string("cache probe bypassed: ") + e.what());
    }

    TaskResult result;
    try {
        result = executor.run(id,task,true);
    } catch (const std::exception&) {
        return ordinary("assembler audit unavailable");
    }
    result.cache_reason = reason;
    try {
        if (!result.diagnostics.empty()) throw std::runtime_error("compiler emitted diagnostics");
        const auto audit = executor.scratch() / (std::to_string(id) + ".as.d");
        for (const auto& file : parse_depfile(contents(audit),task.directory))
            // A second spelling can be a symlink that points somewhere else on the next build.
            if (file != task.inputs.front() && file != source_label) throw std::runtime_error("extra assembler input");
        if (scan("after.log").key != key.key) throw std::runtime_error("inputs changed during compilation");
        objects_.put(key.key,output);
        remember(state,key);
    } catch (const std::exception& e) {
        result.cache_reason = std::string("compiled without publishing: ") + e.what();
    }
    return result;
}

}  // namespace buildflow
