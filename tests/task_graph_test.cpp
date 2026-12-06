#include "graph/task_graph.hpp"

#include <gtest/gtest.h>

#include <stdexcept>
#include <string_view>
#include <utility>

namespace buildflow {
namespace {

Task make_task(std::filesystem::path output, std::vector<TaskId> predecessors = {}) {
    Task task;
    task.directory = "/project";
    task.output = std::move(output);
    task.predecessors = std::move(predecessors);
    return task;
}

TEST(TaskGraphTest, ObjectsFeedOneLinkTask) {
    auto first = make_task("first.o");
    auto second = make_task("second.o");
    first.inputs.emplace_back("/project/shared.hpp");
    second.inputs = first.inputs;
    auto link = make_task("program", {0, 1});
    link.kind = TaskKind::Link;
    const TaskGraph graph({first, second, link});

    EXPECT_EQ(graph.tasks()[2].kind, TaskKind::Link);
    EXPECT_TRUE(graph.tasks()[0].predecessors.empty());
    EXPECT_TRUE(graph.tasks()[1].predecessors.empty());
    EXPECT_EQ(graph.successors(0), std::vector<TaskId>{2});
    EXPECT_EQ(graph.successors(1), std::vector<TaskId>{2});
    EXPECT_TRUE(graph.successors(2).empty());
}

TEST(TaskGraphTest, SortsTasksDeclaredBeforeTheirPredecessors) {
    const TaskGraph graph({make_task("linked", {1, 2}),
                           make_task("left", {3}),
                           make_task("right", {3}),
                           make_task("root")});

    EXPECT_EQ(graph.topological_order(), (std::vector<TaskId>{3, 1, 2, 0}));
}

TEST(TaskGraphTest, ReportsTheCycleWithoutIncludingDependentTasks) {
    try {
        const TaskGraph graph({make_task("program", {1}),
                               make_task("first.o", {2}),
                               make_task("second.o", {1})});
        FAIL() << "cyclic graph was accepted";
    } catch (const std::invalid_argument& error) {
        EXPECT_EQ(std::string_view(error.what()), "dependency cycle: first.o -> second.o -> first.o");
    }
}

TEST(TaskGraphTest, RejectsInvalidPredecessorsAndDuplicateProducers) {
    EXPECT_THROW(TaskGraph({make_task("first.o", {2})}), std::invalid_argument);
    EXPECT_THROW(TaskGraph({make_task("x"), make_task("y", {0, 0})}), std::invalid_argument);
    EXPECT_THROW(TaskGraph({make_task("out/first.o"), make_task("out/./first.o")}),
                 std::invalid_argument);
}

}  // namespace
}  // namespace buildflow
