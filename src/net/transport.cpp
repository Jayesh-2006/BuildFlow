#include "net/transport.hpp"

#include <cerrno>
#include <limits>
#include <poll.h>
#include <sys/socket.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace buildflow::wire {
namespace {

void put_number(std::string& bytes, std::uint64_t value, int width) {
    for (int shift = (width - 1) * 8; shift >= 0; shift -= 8)
        bytes.push_back(static_cast<char>((value >> shift) & 255));
}

bool receive(int fd, char* bytes, std::size_t length, std::size_t& offset) {
    while (offset < length) {
        const auto count = ::recv(fd, bytes + offset, length - offset, MSG_DONTWAIT);
        if (count == 0) throw ProtocolError("worker connection closed");
        if (count < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return false;
            throw ProtocolError("worker socket read failed");
        }
        offset += static_cast<std::size_t>(count);
    }
    return true;
}

}  // namespace

void system_error(const char* action) {
    throw std::system_error(errno, std::generic_category(), action);
}

Socket::~Socket() { close(); }
Socket::Socket(Socket&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
Socket& Socket::operator=(Socket&& other) noexcept {
    close();
    fd_ = std::exchange(other.fd_, -1);
    return *this;
}
void Socket::close() {
    if (fd_ >= 0) ::close(std::exchange(fd_, -1));
}

void put_u32(std::string& bytes, std::uint32_t value) { put_number(bytes, value, 4); }
void put_u64(std::string& bytes, std::uint64_t value) { put_number(bytes, value, 8); }

void put_string(std::string& bytes, std::string_view value) {
    if (value.size() > max_frame) throw ProtocolError("worker string too long");
    put_u32(bytes, static_cast<std::uint32_t>(value.size()));
    bytes += value;
}

std::string encode(Assignment job) {
    std::string bytes;
    put_u64(bytes, job.build);
    put_u64(bytes, job.task);
    put_u64(bytes, job.attempt);
    return bytes;
}

std::string encode(Frame frame) {
    if (frame.payload.size() >= max_frame) throw ProtocolError("worker frame too large");
    std::string bytes;
    put_u32(bytes, static_cast<std::uint32_t>(frame.payload.size() + 1));
    bytes += static_cast<char>(frame.type);
    bytes += frame.payload;
    return bytes;
}

std::uint64_t Reader::number(std::size_t width) {
    if (width > bytes_.size()) throw ProtocolError("truncated worker number");
    std::uint64_t value = 0;
    for (unsigned char byte : bytes_.substr(0, width)) value = (value << 8) | byte;
    bytes_.remove_prefix(width);
    return value;
}
std::uint32_t Reader::u32() { return static_cast<std::uint32_t>(number(4)); }
std::uint64_t Reader::u64() { return number(8); }

std::string Reader::string() {
    const auto size = u32();
    if (size > bytes_.size()) throw ProtocolError("truncated worker string");
    std::string result(bytes_.substr(0, size));
    if (result.find('\0') != result.npos) throw ProtocolError("NUL in worker string");
    bytes_.remove_prefix(size);
    return result;
}

Assignment Reader::assignment() {
    const auto build = u64();
    const auto task = u64();
    const auto attempt = u64();
    if (task > std::numeric_limits<TaskId>::max()) throw ProtocolError("invalid worker task ID");
    return {build, static_cast<TaskId>(task), attempt};
}

void Reader::end() const {
    if (!bytes_.empty()) throw ProtocolError("unexpected worker payload");
}

std::optional<Frame> Receiver::read(int fd) {
    if (frame_.empty()) {
        if (!receive(fd, header_.data(), header_.size(), offset_)) return {};
        const auto length = Reader({header_.data(), header_.size()}).u32();
        if (!length || length > max_frame) throw ProtocolError("invalid worker frame length");
        frame_.resize(length);
        offset_ = 0;
    }
    if (!receive(fd, frame_.data(), frame_.size(), offset_)) return {};
    const auto type = static_cast<Type>(frame_[0]);
    if (type < Type::Pull || type > Type::Diagnostics) throw ProtocolError("unknown worker message");
    Frame result{type, frame_.substr(1)};
    frame_.clear();
    offset_ = 0;
    return result;
}

bool flush(int fd, const std::string& bytes, std::size_t& offset) {
    while (offset < bytes.size()) {
        const auto count = ::send(fd, bytes.data() + offset, bytes.size() - offset, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (count < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return false;
            throw ProtocolError("worker socket write failed");
        }
        if (count == 0) throw ProtocolError("worker socket write made no progress");
        offset += static_cast<std::size_t>(count);
    }
    return true;
}

bool wait_socket(int fd, short events, int milliseconds) {
    pollfd item{fd, events, 0};
    int count;
    do {
        count = ::poll(&item, 1, milliseconds);
    } while (count < 0 && errno == EINTR);
    if (count < 0) system_error("poll worker socket");
    return count != 0;
}

}  // namespace buildflow::wire
