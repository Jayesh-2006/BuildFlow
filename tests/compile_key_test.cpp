#include "cache/compile_key.hpp"
#include "cache/gcc_probe.hpp"
#include <gtest/gtest.h>
#include <sstream>

namespace buildflow {
namespace {

TEST(CompileKeyTest, ReplacingReportedCompilerVersionChangesTheCompileKey) {
    // Keep every path and file fixed and change only the reported version.
    const auto file = std::filesystem::canonical(__FILE__);
    GccToolchain tools{file, file, file, "gcc 1", "x86_64", "target options", "specs", {file}};
    Task task;
    task.directory = file.parent_path();
    task.inputs = {file};
    task.output = "fixture.o";
    task.arguments = {"g++", "-c", file.string(), "-o", "fixture.o"};
    const auto before = fingerprint_compile(task, {}, fingerprint_toolchain(tools), file, {file});
    tools.version = "gcc 2";
    const auto after = fingerprint_compile(task, {}, fingerprint_toolchain(tools), file, {file});
    EXPECT_NE(before.key, after.key);
    EXPECT_NE(before.toolchain, after.toolchain);
    EXPECT_EQ(before.command, after.command);
    EXPECT_EQ(before.inputs, after.inputs);
}

TEST(CompileKeyTest, OnlyReviewedWarningPragmasPassTheStreamCheck) {
    std::istringstream ordinary("#pragma GCC diagnostic push\n#pragma GCC diagnostic ignored \"-Wpedantic\"\n"
                                "#pragma GCC diagnostic pop\n");
    EXPECT_TRUE(gcc_preprocessor_bypass(ordinary).empty());
    std::istringstream volatile_macro("#pragma GCC diagnostic ignored \"-Wdate-time\"\n");
    EXPECT_FALSE(gcc_preprocessor_bypass(volatile_macro).empty());
}

}  // namespace
}  // namespace buildflow
