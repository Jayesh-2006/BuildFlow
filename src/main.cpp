#include "executor/local.hpp"
#include "cache/local_cache.hpp"
#include "graph/compilation_database.hpp"
#include "net/coordinator.hpp"
#include "scheduler/profile.hpp"
#include "scheduler/scheduler.hpp"

#include <charconv>
#include <chrono>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace {
constexpr auto usage =
    "Usage: buildflow [-j N | --workers N] [--link-dir DIR] [--schedule fifo|critical-path] [--profile FILE]\n"
    "                 [--print-profile] [--cache-dir DIR] [--explain] compile_commands.json -- linker [args...]\n"
    "  --print-profile   Write task durations and output paths to stdout after a successful build\n"
    "  --profile FILE    Supply durations from --print-profile for critical-path scheduling\n"
    "  --workers N       Use 1 to 64 local TCP worker processes with FIFO scheduling\n";
}

int main(int argc, char** argv) {
    using namespace buildflow;
    try {
        std::size_t jobs = 1;
        bool local_jobs = false;
        std::size_t workers = 0;
        std::filesystem::path directory = std::filesystem::current_path();
        std::filesystem::path database;
        std::string_view schedule = "fifo";
        std::filesystem::path profile;
        bool print_timings = false;
        std::filesystem::path cache_dir;
        bool explain = false;
        int i = 1;
        for (; i < argc && std::string_view(argv[i]) != "--"; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--help") {
                std::cout << usage;
                return 0;
            }
            if (arg == "-j" && i + 1 < argc) {
                local_jobs = true;
                const std::string_view value = argv[++i];
                auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), jobs);
                if (error != std::errc{} || end != value.data() + value.size() || !jobs)
                    throw std::invalid_argument("expected positive job count");
            } else if (arg == "--workers" && i + 1 < argc) {
                const std::string_view value = argv[++i];
                const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), workers);
                if (error != std::errc{} || end != value.data() + value.size() || !workers || workers > 64)
                    throw std::invalid_argument("expected a worker count from 1 to 64");
            } else if (arg == "--link-dir" && i + 1 < argc) {
                directory = argv[++i];
            } else if (arg == "--schedule" && i + 1 < argc) {
                schedule = argv[++i];
                if (schedule != "fifo" && schedule != "critical-path")
                    throw std::invalid_argument("unknown schedule: " + std::string(schedule));
            } else if (arg == "--profile" && i + 1 < argc) {
                profile = argv[++i];
            } else if (arg == "--print-profile") {
                print_timings = true;
            } else if (arg == "--cache-dir" && i + 1 < argc) {
                cache_dir = argv[++i];
            } else if (arg == "--explain") {
                explain = true;
            } else if (database.empty() && !arg.starts_with('-')) {
                database = arg;
            } else {
                throw std::invalid_argument(usage);
            }
        }
        if (database.empty() || ++i >= argc) throw std::invalid_argument(usage);
        if (schedule == "critical-path" && profile.empty())
            throw std::invalid_argument("critical-path scheduling requires --profile FILE");
        if (schedule == "fifo" && !profile.empty())
            throw std::invalid_argument("--profile requires --schedule critical-path");
        if (workers && (local_jobs || !cache_dir.empty() || print_timings || schedule != "fifo"))
            throw std::invalid_argument("--workers requires FIFO and cannot be combined with -j, caching or profiling");
        const auto graph = load_build(database, directory, {argv + i, argv + argc});
        LocalExecutor executor;
        std::optional<LocalCache> cache;
        if (!cache_dir.empty()) {
            cache.emplace(cache_dir);
            cache->check_build_paths(graph);
        }
        std::vector<TaskResult> results(graph.tasks().size());
        std::vector<std::uint64_t> elapsed_us(print_timings ? results.size() : 0);
        const auto execute = [&](TaskId id) {
            using Clock = std::chrono::steady_clock;
            const auto start = print_timings ? Clock::now() : Clock::time_point{};
            results[id] = cache ? cache->run(executor,id,graph.tasks()[id]) : executor.run(id, graph.tasks()[id]);
            if (print_timings)
                elapsed_us[id] = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
        };
        if (workers) run_with_workers(graph, workers, executor, results);
        else if (schedule == "fifo") run_fifo(graph, jobs, execute);
        else run_critical_path(graph, jobs, read_profile(profile, graph), execute);
        if (print_timings) print_profile(std::cout, graph, elapsed_us);
        for (TaskId id = 0; id < results.size(); ++id) {
            std::cerr << results[id].diagnostics;
            const auto& task = graph.tasks()[id];
            if (explain && task.kind == TaskKind::Compile)
                std::cerr << task.output << ": " << (cache ? results[id].cache_reason : "cache disabled") << '\n';
            if (print_timings) continue;
            const auto action = task.kind == TaskKind::Link ? "Linked " : (results[id].reused ? "Reused " : "Compiled ");
            std::cout << action << task.output;
            if (task.kind == TaskKind::Compile)
                std::cout << " (" << results[id].dependencies.size() << " input files)";
            std::cout << '\n';
        }
    } catch (const std::exception& e) {
        std::cerr << "buildflow: " << e.what() << '\n';
        return 1;
    }
}
