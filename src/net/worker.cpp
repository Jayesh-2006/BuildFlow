#include "net/worker.hpp"
#include "net/transport.hpp"

#include <array>
#include <fstream>
#include <future>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

namespace buildflow {
namespace {
using namespace wire;
using namespace std::chrono_literals;

class WorkerSession {
public:
    WorkerSession(int fd, const LocalExecutor& executor) : fd_(fd), executor_(executor) {}
    void run();

private:
    void send(Frame frame);
    Frame receive();
    void compile(Assignment job, const Task& task);
    void diagnostics(Assignment job, std::string_view bytes);
    void heartbeat();

    int fd_;
    const LocalExecutor& executor_;
    Receiver receiver_;
    WorkerClock::time_point next_heartbeat_{};
};

void WorkerSession::send(Frame frame) {
    const auto bytes = encode(std::move(frame));
    std::size_t offset = 0;
    while (!flush(fd_, bytes, offset)) wait_socket(fd_, POLLOUT, -1);
}

Frame WorkerSession::receive() {
    for (;;) {
        if (auto frame = receiver_.read(fd_)) return std::move(*frame);
        wait_socket(fd_, POLLIN, -1);
    }
}

void WorkerSession::heartbeat() {
    if (WorkerClock::now() < next_heartbeat_) return;
    send({Type::Heartbeat, {}});
    next_heartbeat_ = WorkerClock::now() + heartbeat_interval;
}

void WorkerSession::diagnostics(Assignment job, std::string_view bytes) {
    while (!bytes.empty()) {
        const auto chunk = bytes.substr(0, 65536);
        heartbeat();
        send({Type::Diagnostics, encode(job) + std::string(chunk)});
        bytes.remove_prefix(chunk.size());
    }
}

void WorkerSession::compile(Assignment job, const Task& task) {
    auto compiler = std::async(std::launch::async, [&] { return executor_.run(job.attempt, task); });
    try {
        while (compiler.wait_until(next_heartbeat_) != std::future_status::ready) heartbeat();
    } catch (const ProtocolError&) {
        // A dead coordinator must also release this worker's compiler descendants.
        ::kill(0, SIGKILL);
        ::_exit(1);
    }

    TaskResult result;
    try {
        result = compiler.get();
    } catch (const std::exception& error) {
        diagnostics(job, error.what());
        auto payload = encode(job);
        put_u32(payload, 1);
        send({Type::Error, std::move(payload)});
        return;
    }
    diagnostics(job, result.diagnostics);
    std::ifstream object(task.output, std::ios::binary);
    std::array<char, 65536> chunk{};
    std::uint64_t size = 0;
    do {
        object.read(chunk.data(), chunk.size());
        const auto count = static_cast<std::size_t>(object.gcount());
        if (count) {
            heartbeat();
            send({Type::Object, encode(job) + std::string(chunk.data(), count)});
            size += count;
        }
    } while (object);
    if (!object.eof() || object.bad() || !size) throw ProtocolError("cannot read worker object");
    auto payload = encode(job);
    put_u64(payload, size);
    send({Type::Success, std::move(payload)});
}

void WorkerSession::run() {
    for (;;) {
        send({Type::Pull, {}});
        auto frame = receive();
        Reader message(frame.payload);
        if (frame.type == Type::Stop) {
            message.end();
            return;
        }
        if (frame.type == Type::Wait) {
            message.end();
            if (wait_socket(fd_, POLLIN, 1000)) {
                auto stop = receive();
                if (stop.type != Type::Stop || !stop.payload.empty())
                    throw ProtocolError("expected coordinator stop");
                return;
            }
            continue;
        }
        if (frame.type != Type::Job) throw ProtocolError("expected compile assignment");
        const auto job = message.assignment();
        Task task;
        task.directory = message.string();
        task.output = message.string();
        const auto count = message.u32();
        if (!count || count > message.rest().size() / 4) throw ProtocolError("invalid worker argument count");
        for (std::uint32_t i = 0; i < count; ++i) task.arguments.push_back(message.string());
        message.end();
        next_heartbeat_ = WorkerClock::now() + heartbeat_interval;
        compile(job, task);
    }
}

}  // namespace

void run_worker(int fd, const LocalExecutor& executor) {
    WorkerSession(fd, executor).run();
}

}  // namespace buildflow
