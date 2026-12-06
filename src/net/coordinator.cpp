#include "net/coordinator.hpp"

#include "cache/gcc_probe.hpp"
#include "net/transport.hpp"
#include "net/worker.hpp"
#include "scanner/depfile.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sstream>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace buildflow {
namespace {
namespace fs = std::filesystem;
using namespace wire;

std::uint64_t build_id() {
    std::uint64_t id;
    if (::getrandom(&id, sizeof(id), 0) != sizeof(id)) system_error("create build ID");
    return id;
}

std::string read_file(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read " + path.string());
    return {std::istreambuf_iterator<char>(input), {}};
}

std::string job_frame(Assignment job, const Task& task, const fs::path& object) {
    auto payload = encode(job);
    put_string(payload, task.directory.native());
    put_string(payload, object.native());
    auto args = task.arguments;
    const auto output = std::find(args.begin() + 1, args.end(), "-o");
    // plan_gcc_probe has checked the output switch and its argument.
    *std::next(output) = object.native();
    put_u32(payload, static_cast<std::uint32_t>(args.size()));
    for (const auto& arg : args) put_string(payload, arg);
    return encode({Type::Job, std::move(payload)});
}

bool system_driver(const Task& task) {
    for (const char* name : {"GCC_EXEC_PREFIX", "COMPILER_PATH", "DEPENDENCIES_OUTPUT",
                             "SUNPRO_DEPENDENCIES", "LD_PRELOAD", "LD_LIBRARY_PATH"})
        if (std::getenv(name)) return false;
    const fs::path driver(task.arguments.front());
    std::error_code error;
    const auto system = fs::canonical(fs::path("/usr/bin") / driver.filename(), error);
    if (error) return false;
    // The system's cc and c++ alternatives can select a different toolchain.
    if (!fs::equivalent(system, "/usr/bin/gcc", error) &&
        !fs::equivalent(system, "/usr/bin/g++", error)) return false;
    if (driver.has_parent_path()) return fs::canonical(task.directory / driver, error) == system && !error;
    const auto* path = std::getenv("PATH");
    if (!path) return false;
    std::istringstream directories(path);
    std::string entry;
    while (std::getline(directories, entry, ':')) {
        const auto candidate = task.directory / entry / driver;
        if (::access(candidate.c_str(), X_OK) == 0)
            return fs::canonical(candidate, error) == system && !error;
    }
    return false;
}

bool can_dispatch(const Task& task, const fs::path& scratch) {
    if (!plan_gcc_probe(task, scratch).bypass_reason.empty() || !system_driver(task)) return false;
    const auto output = task.directory / task.output;
    // GCC can overwrite an existing object in place where we cannot stage a rename.
    if (::access(output.parent_path().c_str(), W_OK | X_OK) != 0) return false;
    struct stat info{};
    if (::lstat(output.c_str(), &info) == 0) {
        if (!S_ISREG(info.st_mode) || info.st_nlink != 1) return false;
    } else if (errno != ENOENT) {
        return false;
    }
    try {
        job_frame({}, task, scratch / "18446744073709551615" / task.output.filename());
        return true;
    } catch (const ProtocolError&) {
        return false;
    }
}

struct Upload {
    Upload(Assignment job, const fs::path& output, const fs::path& scratch)
        : job(job), scratch_prefix(scratch / std::to_string(job.attempt)) {
        auto pattern = (output.parent_path() / ".buildflow-XXXXXX").native();
        if (!::mkdtemp(pattern.data())) system_error("stage worker result");
        directory = pattern;
    }
    ~Upload() {
        std::error_code ignored;
        fs::remove_all(directory, ignored);
        fs::remove_all(scratch_prefix, ignored);
        fs::remove(scratch_prefix.string() + ".d", ignored);
        fs::remove(scratch_prefix.string() + ".log", ignored);
    }

    void append(Type type, std::string_view bytes) {
        if (type == Type::Object) size += bytes.size();
        const auto path = directory / (type == Type::Object ? "object" : "diagnostics");
        std::ofstream file(path, std::ios::binary | std::ios::app);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        file.close();
        if (!file) throw std::runtime_error("cannot write staged worker result");
    }

    std::string diagnostics() const {
        const auto path = directory / "diagnostics";
        return fs::exists(path) ? read_file(path) : std::string{};
    }

    Assignment job;
    fs::path scratch_prefix;
    fs::path directory;
    std::uint64_t size = 0;
};

struct Peer {
    ~Peer() { stop(); }

    void stop() {
        socket.close();
        if (pid > 0) {
            // Keep the child unreaped until after killing its process group. GCC
            // descendants can still exist when the worker itself has been killed.
            if (::kill(-pid, SIGKILL) == -1 && errno == ESRCH) ::kill(pid, SIGKILL);
            while (::waitpid(pid, nullptr, 0) == -1 && errno == EINTR) {}
            pid = -1;
        }
        upload.reset();
    }

    void reply(std::string bytes) {
        if (!pending.empty()) throw ProtocolError("overlapping worker replies");
        pending = std::move(bytes);
        sent = 0;
        send();
    }

    void send() {
        if (flush(socket.get(), pending, sent)) pending.clear();
    }

    pid_t pid = -1;
    Socket socket;
    WorkerId id = 0;
    Receiver receiver;
    std::optional<Upload> upload;
    std::string pending;
    std::size_t sent = 0;
};

class Coordinator {
public:
    Coordinator(const TaskGraph& graph, std::vector<TaskId> ready, std::vector<TaskResult>& results,
                const LocalExecutor& worker_executor)
        : graph_(graph), results_(results), executor_(worker_executor),
          attempts_(build_id(), std::move(ready), heartbeat_timeout) {}

    void run(std::size_t workers);

private:
    void start(Peer& peer, int listener, const sockaddr_in& address);
    void handle(Peer& peer, Frame frame);
    void pull(Peer& peer);
    void retire(Peer& peer, const char* reason);

    const TaskGraph& graph_;
    std::vector<TaskResult>& results_;
    const LocalExecutor& executor_;
    Attempts attempts_;
    std::deque<Peer> peers_;
};

void Coordinator::start(Peer& peer, int listener, const sockaddr_in& address) {
    peer.pid = ::fork();
    if (peer.pid < 0) system_error("fork worker");
    if (peer.pid == 0) {
        if (::setpgid(0, 0) < 0) ::_exit(1);
        ::close(listener);
        for (auto& other : peers_) other.socket.close();
        try {
            Socket connection(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
            if (connection.get() < 0 ||
                ::connect(connection.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0)
                system_error("connect to coordinator");
            run_worker(connection.get(), executor_);
            ::_exit(0);
        } catch (const std::exception&) {
            ::_exit(1);
        }
    }

    if (!wait_socket(listener, POLLIN, 3000)) throw std::runtime_error("worker did not connect");
    peer.socket = Socket(::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC));
    if (peer.socket.get() < 0) system_error("accept worker");
}

void Coordinator::retire(Peer& peer, const char* reason) {
    std::cerr << "Lost worker " << peer.pid << " (" << reason << ")";
    if (peer.upload) std::cerr << ", returning task " << peer.upload->job.task << " to the ready queue";
    std::cerr << '\n';
    attempts_.disconnect(peer.id);
    peer.stop();
}

void Coordinator::pull(Peer& peer) {
    if (peer.upload) throw ProtocolError("worker pulled while compiling");
    const auto job = attempts_.pull(peer.id, WorkerClock::now());
    if (!job) {
        peer.reply(encode({Type::Wait, {}}));
        return;
    }
    const auto& task = graph_.tasks().at(job->task);
    peer.upload.emplace(*job, task.directory / task.output, executor_.scratch());
    const auto& stage = peer.upload->scratch_prefix;
    fs::create_directory(stage);
    std::cerr << "Worker " << peer.pid << " assigned task " << job->task
              << " attempt " << job->attempt << '\n';
    peer.reply(job_frame(*job, task, stage / task.output.filename()));
}

void Coordinator::handle(Peer& peer, Frame frame) {
    Reader message(frame.payload);
    const auto now = WorkerClock::now();
    switch (frame.type) {
    case Type::Pull:
        message.end();
        pull(peer);
        return;
    case Type::Heartbeat:
        message.end();
        attempts_.heartbeat(peer.id, now);
        return;
    case Type::Object:
    case Type::Diagnostics:
    case Type::Success:
    case Type::Error:
        break;
    default:
        throw ProtocolError("unexpected worker frame");
    }

    const auto job = message.assignment();
    std::uint64_t size = 0;
    if (frame.type == Type::Success) {
        size = message.u64();
        message.end();
    } else if (frame.type == Type::Error) {
        if (message.u32() == 0) throw ProtocolError("invalid worker error code");
        message.end();
    } else if (message.rest().empty()) {
        throw ProtocolError("empty worker data chunk");
    }
    if (!peer.upload || peer.upload->job != job) return;

    auto& upload = *peer.upload;
    if (frame.type == Type::Object || frame.type == Type::Diagnostics) {
        if (attempts_.progress(peer.id, job, now)) upload.append(frame.type, message.rest());
        return;
    }
    if (frame.type == Type::Error) {
        attempts_.compile_failure(peer.id, job, WorkerClock::now(), upload.diagnostics());
        return;
    }
    if (!size || size != upload.size) throw ProtocolError("incomplete worker object");

    const auto& task = graph_.tasks().at(job.task);
    if (attempts_.success(peer.id, job, WorkerClock::now(), [&] {
        auto& result = results_.at(job.task);
        result.diagnostics = upload.diagnostics();
        const auto depfile = executor_.scratch() / (std::to_string(job.attempt) + ".d");
        result.dependencies = parse_depfile(read_file(depfile), task.directory);
        fs::rename(upload.directory / "object", task.directory / task.output);
    })) peer.upload.reset();
}

void Coordinator::run(std::size_t workers) {
    Socket listener(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (listener.get() < 0) system_error("create coordinator socket");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof(address);
    if (::bind(listener.get(), reinterpret_cast<const sockaddr*>(&address), length) < 0 ||
        ::listen(listener.get(), 1) < 0 ||
        ::getsockname(listener.get(), reinterpret_cast<sockaddr*>(&address), &length) < 0)
        system_error("listen on loopback");

    for (std::size_t i = 0; i < workers; ++i) {
        peers_.emplace_back();
        start(peers_.back(), listener.get(), address);
    }
    listener.close();
    // Start the heartbeat clocks when we can service every registered socket.
    const auto ready = WorkerClock::now();
    for (auto& peer : peers_) peer.id = attempts_.connect(ready);

    std::vector<pollfd> descriptors(workers);
    while (!attempts_.done() && attempts_.failure().empty()) {
        for (std::size_t i = 0; i < workers; ++i) {
            auto& peer = peers_[i];
            const short events = static_cast<short>(POLLIN | (peer.pending.empty() ? 0 : POLLOUT));
            descriptors[i] = {peer.socket.get(), events, 0};
        }
        if (::poll(descriptors.data(), descriptors.size(), 100) < 0 && errno != EINTR)
            system_error("poll workers");

        for (std::size_t i = 0; i < workers; ++i) {
            if (attempts_.done() || !attempts_.failure().empty()) break;
            auto& peer = peers_[i];
            if (peer.socket.get() < 0) continue;
            attempts_.expire(WorkerClock::now());
            if (!attempts_.connected(peer.id)) {
                retire(peer, "heartbeat timeout");
                continue;
            }
            const auto events = descriptors[i].revents;
            try {
                if (events & POLLOUT) peer.send();
                if (events & (POLLIN | POLLHUP | POLLERR | POLLNVAL))
                    if (auto frame = peer.receiver.read(peer.socket.get())) handle(peer, std::move(*frame));
            } catch (const ProtocolError& error) {
                retire(peer, error.what());
            }
        }
    }
    if (!attempts_.failure().empty()) throw std::runtime_error(attempts_.failure());
}

}  // namespace

void run_with_workers(const TaskGraph& graph, std::size_t workers, const LocalExecutor& local,
                      std::vector<TaskResult>& results) {
    LocalExecutor worker_executor;
    std::vector<TaskId> ready;
    std::vector<TaskId> links;
    for (const auto id : graph.topological_order()) {
        const auto& task = graph.tasks().at(id);
        if (task.kind == TaskKind::Link) links.push_back(id);
        else if (!task.predecessors.empty()) throw std::logic_error("worker mode needs independent compiles");
        else if (can_dispatch(task, worker_executor.scratch())) ready.push_back(id);
        else results.at(id) = local.run(id, task);
    }
    if (!ready.empty()) Coordinator(graph, std::move(ready), results, worker_executor).run(workers);
    for (const auto id : links) results.at(id) = local.run(id, graph.tasks().at(id));
}

}  // namespace buildflow
