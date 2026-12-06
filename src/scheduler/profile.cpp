#include "scheduler/profile.hpp"

#include <charconv>
#include <fstream>
#include <iomanip>
#include <stdexcept>
#include <unordered_map>

namespace buildflow {
namespace {

constexpr auto signature = "buildflow-profile-v1";

std::string output_key(const Task& task) {
    return (task.directory / task.output).lexically_normal().string();
}

}  // namespace

void print_profile(std::ostream& out, const TaskGraph& graph,
                   const std::vector<std::uint64_t>& elapsed_us) {
    out << signature << '\n';
    for (TaskId id = 0; id < graph.tasks().size(); ++id)
        out << elapsed_us.at(id) << ' ' << std::quoted(output_key(graph.tasks()[id])) << '\n';
    if (!out.flush()) throw std::runtime_error("could not write timing profile");
}

std::vector<std::uint64_t> read_profile(const std::filesystem::path& file, const TaskGraph& graph) {
    std::ifstream input(file);
    if (!input) throw std::runtime_error("cannot open timing profile: " + file.string());
    std::string header;
    if (!std::getline(input, header) || header != signature)
        throw std::runtime_error("invalid timing profile header");
    std::unordered_map<std::string, std::uint64_t> by_output;
    std::string token, output;
    while (input >> token) {
        std::uint64_t duration = 0;
        const auto end = token.data() + token.size();
        const auto parsed = std::from_chars(token.data(), end, duration);
        input >> std::ws;
        if (parsed.ec != std::errc{} || parsed.ptr != end || input.peek() != '"' ||
            !(input >> std::quoted(output)))
            throw std::runtime_error("invalid timing profile entry");
        if (!by_output.emplace(output, duration).second)
            throw std::runtime_error("duplicate timing profile entry: " + output);
    }
    if (input.bad()) throw std::runtime_error("could not read timing profile");
    std::vector<std::uint64_t> durations;
    for (const auto& task : graph.tasks()) {
        const auto key = output_key(task);
        const auto found = by_output.find(key);
        if (found == by_output.end()) throw std::runtime_error("timing profile missing output: " + key);
        durations.push_back(found->second);
    }
    return durations;
}

}  // namespace buildflow
