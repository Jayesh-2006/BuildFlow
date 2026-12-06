#include "scheduler/scheduler.hpp"
#include <gtest/gtest.h>

#include <atomic>
#include <latch>
#include <stdexcept>

namespace buildflow {
namespace {

TaskGraph compile_and_link() {
    std::vector<Task> tasks(3);
    tasks[0].output = "a.o";
    tasks[1].output = "b.o";
    tasks[2].output = "app";
    tasks[2].kind = TaskKind::Link;
    tasks[2].predecessors = {0, 1};
    return TaskGraph(std::move(tasks));
}

TEST(SchedulerTest, FirstFailureStopsFurtherFifoDispatches) {
    std::vector<TaskId> started;
    EXPECT_THROW(run_fifo(compile_and_link(), 1, [&](TaskId id) {
        started.push_back(id);
        throw std::runtime_error("compile failed");
    }), std::runtime_error);
    EXPECT_EQ(started, std::vector<TaskId>{0});
}

TEST(SchedulerTest, IndependentTasksOverlapAndFailurePreventsLinking) {
    std::latch compiling(2);
    std::atomic<bool> finished{false};
    std::atomic<bool> linked{false};
    EXPECT_THROW(run_fifo(compile_and_link(), 2, [&](TaskId id) {
        if (id == 2) {
            linked = true;
            return;
        }
        compiling.arrive_and_wait();
        if (id == 0) throw std::runtime_error("compile failed");
        finished = true;
    }), std::runtime_error);
    EXPECT_TRUE(finished);
    EXPECT_FALSE(linked);
}

}  // namespace
}  // namespace buildflow
