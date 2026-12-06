#include "executor/local.hpp"
#include "scanner/depfile.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <optional>
#include <spawn.h>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace buildflow {
namespace {

void check(int error, const char* operation) {
    if (error) throw std::system_error(error, std::generic_category(), operation);
}

struct SpawnActions {
    posix_spawn_file_actions_t actions;
    SpawnActions() { check(posix_spawn_file_actions_init(&actions), "prepare child process"); }
    ~SpawnActions() { posix_spawn_file_actions_destroy(&actions); }
};

std::string read_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot read " + path.string());
    return {std::istreambuf_iterator<char>(file), {}};
}

std::optional<struct stat> output_status(const std::filesystem::path& path) {
    struct stat info{};
    if (::stat(path.c_str(), &info) == 0) return info;
    if (errno == ENOENT) return std::nullopt;
    throw std::system_error(errno, std::generic_category(), path.string());
}

}  // namespace

std::string launch(const std::filesystem::path& directory, std::vector<std::string> args,
                   const std::filesystem::path& log) {
    std::vector<char*> argv;
    for (auto& arg : args) argv.push_back(arg.data());
    argv.push_back(nullptr);

    SpawnActions child;
    check(posix_spawn_file_actions_addchdir_np(&child.actions, directory.c_str()), "set working directory");
    check(posix_spawn_file_actions_addopen(&child.actions, STDOUT_FILENO, log.c_str(),
                                           O_WRONLY | O_CREAT | O_EXCL, 0600), "capture stdout");
    check(posix_spawn_file_actions_adddup2(&child.actions, STDOUT_FILENO, STDERR_FILENO), "capture stderr");
    pid_t pid;
    check(posix_spawnp(&pid, argv.front(), &child.actions, nullptr, argv.data(), environ), "start process");
    int status;
    while (waitpid(pid, &status, 0) == -1) {
        if (errno != EINTR) check(errno, "wait for process");
    }
    auto diagnostics = read_file(log);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return diagnostics;
    const auto reason = WIFSIGNALED(status) ? "signal " + std::to_string(WTERMSIG(status))
                                           : "exit " + std::to_string(WEXITSTATUS(status));
    throw std::runtime_error(reason + "\n" + diagnostics);
}

LocalExecutor::LocalExecutor() {
    char pattern[] = "/tmp/buildflow-XXXXXX";
    if (!mkdtemp(pattern)) check(errno, "create build scratch directory");
    scratch_ = pattern;
}

LocalExecutor::~LocalExecutor() {
    std::error_code ignored;
    std::filesystem::remove_all(scratch_, ignored);
}

TaskResult LocalExecutor::run(TaskId id, const Task& task, bool audit_assembler) const {
    const auto prefix = scratch_ / std::to_string(id);
    const std::filesystem::path depfile = task.depfile.empty()
        ? std::filesystem::path(prefix.string() + ".d") : task.directory / task.depfile;
    auto args = task.arguments;
    if (audit_assembler) args.insert(args.end(), {"-pipe", "-Wa,--MD," + prefix.string() + ".as.d"});
    if (task.kind == TaskKind::Compile) {
        if (std::find(args.begin(), args.end(), "-MD") == args.end() &&
            std::find(args.begin(), args.end(), "-MMD") == args.end())
            args.emplace_back("-MMD");
        args.insert(args.end(), {"-MF", depfile.string()});
        if (task.depfile.empty()) args.insert(args.end(), {"-MT", "buildflow_object"});
    }

    try {
        const auto output = task.directory / task.output;
        const auto before = output_status(output);
        TaskResult result;
        result.diagnostics = launch(task.directory, args, prefix.string() + (audit_assembler ? ".audit.log" : ".log"));
        const auto after = output_status(output);
        if (!after || !S_ISREG(after->st_mode))
            throw std::runtime_error("command completed without output " + task.output.string());
        if (before && before->st_dev == after->st_dev && before->st_ino == after->st_ino &&
            before->st_size == after->st_size && before->st_ctim.tv_sec == after->st_ctim.tv_sec &&
            before->st_ctim.tv_nsec == after->st_ctim.tv_nsec)
            throw std::runtime_error("command left old output untouched: " + task.output.string());
        if (task.kind == TaskKind::Compile)
            result.dependencies = parse_depfile(read_file(depfile), task.directory);
        return result;
    } catch (const std::exception& e) {
        std::ostringstream report;
        report << "in " << task.directory << "\ncommand:";
        for (const auto& arg : args) report << ' ' << std::quoted(arg);
        report << '\n' << e.what();
        throw std::runtime_error(report.str());
    }
}

}  // namespace buildflow
