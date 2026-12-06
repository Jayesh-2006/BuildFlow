#pragma once

#include "net/attempts.hpp"

#include <array>
#include <stdexcept>
#include <string_view>

namespace buildflow::wire {

constexpr std::size_t max_frame = 1024 * 1024;
constexpr auto heartbeat_interval = std::chrono::seconds(1);
constexpr auto heartbeat_timeout = heartbeat_interval * 3;

enum class Type : char { Pull = 1, Job, Wait, Heartbeat, Object, Success, Error, Stop, Diagnostics };

class ProtocolError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class Socket {
public:
    explicit Socket(int fd = -1) : fd_(fd) {}
    ~Socket();
    Socket(Socket&& other) noexcept;
    Socket& operator=(Socket&& other) noexcept;
    int get() const { return fd_; }
    void close();
private:
    int fd_;
};

struct Frame {
    Type type;
    std::string payload;
};

void put_u32(std::string& bytes, std::uint32_t value);
void put_u64(std::string& bytes, std::uint64_t value);
void put_string(std::string& bytes, std::string_view value);
std::string encode(Assignment job);
std::string encode(Frame frame);

class Reader {
public:
    explicit Reader(std::string_view bytes) : bytes_(bytes) {}
    std::uint32_t u32();
    std::uint64_t u64();
    std::string string();
    Assignment assignment();
    std::string_view rest() const { return bytes_; }
    void end() const;
private:
    std::uint64_t number(std::size_t width);
    std::string_view bytes_;
};

// A call assembles at most one frame. EOF discards any incomplete frame.
class Receiver {
public:
    std::optional<Frame> read(int fd);
private:
    std::array<char, 4> header_{};
    std::string frame_;
    std::size_t offset_ = 0;
};

// Returns false if the next write would block.
bool flush(int fd, const std::string& bytes, std::size_t& offset);
bool wait_socket(int fd, short events, int milliseconds);
[[noreturn]] void system_error(const char* action);

}  // namespace buildflow::wire
