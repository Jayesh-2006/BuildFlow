#include "net/transport.hpp"
#include "net/worker.hpp"

#include <gtest/gtest.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>

namespace buildflow::wire {
namespace {

TEST(WorkerTransport, FirstPullCanWaitForTheRestOfThePoolToStart) {
    int fds[2];
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    Socket worker(fds[0]);
    LocalExecutor executor;
    std::jthread coordinator([socket = Socket(fds[1])]() {
        ASSERT_TRUE(wait_socket(socket.get(), POLLIN, 3000));
        Receiver receiver;
        const auto frame = receiver.read(socket.get());
        ASSERT_TRUE(frame);
        ASSERT_EQ(frame->type, Type::Pull);
        std::this_thread::sleep_for(heartbeat_timeout + std::chrono::milliseconds(250));
        std::size_t offset = 0;
        EXPECT_TRUE(flush(socket.get(), encode({Type::Stop, {}}), offset));
    });
    EXPECT_NO_THROW(run_worker(worker.get(), executor));
}

TEST(WorkerTransport, ReadsSplitLengthAndPayloadBeforeReturningAFrame) {
    int fds[2];
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    Socket writer(fds[0]);
    Socket reader(fds[1]);
    Receiver receiver;
    const auto bytes = encode({Type::Object, encode(Assignment{1, 2, 3}) + "object data"});
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        ASSERT_EQ(::send(writer.get(), bytes.data() + i, 1, MSG_NOSIGNAL), 1);
        const auto frame = receiver.read(reader.get());
        if (i + 1 < bytes.size()) {
            ASSERT_FALSE(frame);
        } else {
            ASSERT_TRUE(frame);
            EXPECT_EQ(frame->type, Type::Object);
            Reader payload(frame->payload);
            EXPECT_EQ(payload.assignment(), (Assignment{1, 2, 3}));
            EXPECT_EQ(payload.rest(), "object data");
        }
    }
}

TEST(WorkerTransport, DisconnectMidObjectDoesNotReturnPartialFrame) {
    int fds[2];
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    Socket writer(fds[0]);
    Socket reader(fds[1]);
    Receiver receiver;
    const auto bytes = encode({Type::Object, encode(Assignment{1, 2, 3}) + "object data"});
    const auto partial_size = static_cast<ssize_t>(bytes.size() - 1);
    ASSERT_EQ(::send(writer.get(), bytes.data(), partial_size, MSG_NOSIGNAL), partial_size);
    EXPECT_FALSE(receiver.read(reader.get()));
    writer.close();
    EXPECT_THROW(receiver.read(reader.get()), ProtocolError);
}

}  // namespace
}  // namespace buildflow::wire
