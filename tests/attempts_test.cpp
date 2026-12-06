#include "net/attempts.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <stdexcept>

namespace buildflow {
namespace {

using namespace std::chrono_literals;
const WorkerClock::time_point start{};

TEST(Attempts, DisconnectReassignsAndOnlyReplacementCanPublish) {
    Attempts jobs(42, {7}, 3s);
    const auto lost = jobs.connect(start);
    const auto survivor = jobs.connect(start);
    const auto first = jobs.pull(lost, start);
    ASSERT_TRUE(first);
    jobs.disconnect(lost);
    jobs.disconnect(lost);

    int published = 0;
    auto publish = [&] { ++published; };
    EXPECT_FALSE(jobs.success(lost, *first, start, publish));
    const auto retry = jobs.pull(survivor, start);
    ASSERT_TRUE(retry);
    EXPECT_EQ(first->task, retry->task);
    EXPECT_NE(first->attempt, retry->attempt);
    EXPECT_FALSE(jobs.compile_failure(lost, *first, start, "late error"));
    EXPECT_FALSE(jobs.success(survivor, *first, start, publish));
    EXPECT_FALSE(jobs.success(lost, *retry, start, publish));
    EXPECT_TRUE(jobs.success(survivor, *retry, start, publish));
    EXPECT_FALSE(jobs.success(lost, *first, start, publish));
    EXPECT_FALSE(jobs.success(survivor, *retry, start, publish));
    EXPECT_EQ(published, 1);
    EXPECT_TRUE(jobs.done());
}

TEST(Attempts, ValidatesEveryIdAndIgnoresDuplicatesDuringNextTask) {
    Attempts jobs(21, {4, 5}, 3s);
    const auto worker = jobs.connect(start);
    const auto first = jobs.pull(worker, start);
    ASSERT_TRUE(first);
    EXPECT_FALSE(jobs.pull(worker, start));
    int published = 0;
    auto publish = [&] { ++published; };
    EXPECT_FALSE(jobs.success(worker, {22, 4, first->attempt}, start, publish));
    EXPECT_FALSE(jobs.success(worker, {21, 5, first->attempt}, start, publish));
    EXPECT_FALSE(jobs.success(worker, {21, 4, first->attempt + 1}, start, publish));
    EXPECT_TRUE(jobs.success(worker, *first, start, publish));
    EXPECT_FALSE(jobs.done());
    const auto second = jobs.pull(worker, start);
    ASSERT_TRUE(second);
    EXPECT_FALSE(jobs.success(worker, *first, start, publish));
    EXPECT_FALSE(jobs.compile_failure(worker, *first, start, "duplicate"));
    EXPECT_TRUE(jobs.success(worker, *second, start, publish));
    EXPECT_EQ(published, 2);
    EXPECT_TRUE(jobs.done());
}

TEST(Attempts, ExactDeadlineRevokesOwnershipBeforeReadingResult) {
    Attempts jobs(21, {4}, 3s);
    const auto silent = jobs.connect(start);
    const auto healthy = jobs.connect(start);
    const auto first = jobs.pull(silent, start);
    ASSERT_TRUE(first);
    EXPECT_TRUE(jobs.heartbeat(healthy, start + 2s));
    EXPECT_FALSE(jobs.success(silent, *first, start + 3s, [] { ADD_FAILURE(); }));
    EXPECT_FALSE(jobs.heartbeat(silent, start + 3s));
    const auto retry = jobs.pull(healthy, start + 3s);
    ASSERT_TRUE(retry);
    EXPECT_EQ(retry->task, first->task);
    EXPECT_TRUE(jobs.success(healthy, *retry, start + 4s, [] {}));
}

TEST(Attempts, SlowCompileKeepsItsAssignmentThroughMultipleTimeoutPeriods) {
    Attempts jobs(21, {4}, 3s);
    const auto slow = jobs.connect(start);
    const auto idle = jobs.connect(start);
    const auto first = jobs.pull(slow, start);
    ASSERT_TRUE(first);
    for (int tick = 1; tick <= 15; ++tick) {
        const auto now = start + std::chrono::seconds(tick);
        EXPECT_TRUE(jobs.heartbeat(slow, now));
        EXPECT_FALSE(jobs.pull(idle, now));
    }
    EXPECT_TRUE(jobs.success(slow, *first, start + 16s, [] {}));
    EXPECT_TRUE(jobs.done());
}

TEST(Attempts, OnlyCurrentUploadProgressExtendsTheDeadline) {
    Attempts jobs(21, {4}, 3s);
    const auto worker = jobs.connect(start);
    const auto job = jobs.pull(worker, start);
    ASSERT_TRUE(job);
    EXPECT_TRUE(jobs.progress(worker, *job, start + 2s));
    EXPECT_TRUE(jobs.progress(worker, *job, start + 4s));
    auto stale = *job;
    ++stale.attempt;
    EXPECT_FALSE(jobs.progress(worker, stale, start + 6s));
    EXPECT_FALSE(jobs.progress(worker, *job, start + 7s));
    EXPECT_EQ(jobs.failure(), "all workers lost");
}

TEST(Attempts, TimerDetectsLossOfEveryWorkerWithoutIncomingFrames) {
    Attempts jobs(21, {4, 5}, 3s);
    const auto worker = jobs.connect(start);
    jobs.connect(start);
    ASSERT_TRUE(jobs.pull(worker, start));
    jobs.expire(start + 3s);
    EXPECT_FALSE(jobs.done());
    EXPECT_EQ(jobs.failure(), "all workers lost");
    EXPECT_THROW(jobs.connect(start + 4s), std::logic_error);
}

TEST(Attempts, CurrentCompilerErrorStopsOtherAssignmentsAndKeepsDiagnostic) {
    Attempts jobs(21, {4, 5}, 3s);
    const auto a = jobs.connect(start);
    const auto b = jobs.connect(start);
    const auto first = jobs.pull(a, start);
    const auto other = jobs.pull(b, start);
    ASSERT_TRUE(first);
    ASSERT_TRUE(other);
    EXPECT_TRUE(jobs.compile_failure(a, *first, start, "missing header"));
    EXPECT_FALSE(jobs.success(b, *other, start, [] { ADD_FAILURE(); }));
    jobs.disconnect(a);
    jobs.disconnect(b);
    EXPECT_EQ(jobs.failure(), "missing header");
    EXPECT_FALSE(jobs.done());
}

TEST(Attempts, PublicationErrorPreventsLinkAndDuplicatePublication) {
    Attempts jobs(21, {4}, 3s);
    const auto worker = jobs.connect(start);
    const auto job = jobs.pull(worker, start);
    ASSERT_TRUE(job);
    EXPECT_THROW(jobs.success(worker, *job, start, [] { throw std::runtime_error("rename failed"); }),
                 std::runtime_error);
    EXPECT_FALSE(jobs.done());
    EXPECT_FALSE(jobs.failure().empty());
    EXPECT_FALSE(jobs.success(worker, *job, start, [] { ADD_FAILURE(); }));
}

}  // namespace
}  // namespace buildflow
