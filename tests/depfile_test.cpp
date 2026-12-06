#include "scanner/depfile.hpp"

#include <gtest/gtest.h>

#include <stdexcept>

namespace buildflow {
namespace {

using std::filesystem::path;

TEST(DepfileTest, ReadsRelativeAndAbsolutePrerequisitesAcrossLines) {
    const auto dependencies = parse_depfile(
        "obj/main.o: main.cpp include/top.hpp \\\n /opt/headers/nested.hpp\n", "/project");

    EXPECT_EQ(dependencies, (std::vector<path>{"/project/main.cpp",
                                               "/project/include/top.hpp",
                                               "/opt/headers/nested.hpp"}));
}

TEST(DepfileTest, HandlesQuotedPathsAndSkipsPhonyRules) {
    const auto dependencies = parse_depfile(
        R"(out\ file.o: main.cpp include/a\ b\#$$.hpp include\dir/b.hpp
include/a\ b\#$$.hpp:
include\dir/b.hpp:
)",
        "/project");

    EXPECT_EQ(dependencies, (std::vector<path>{"/project/main.cpp",
                                               "/project/include/a b#$.hpp",
                                               R"(/project/include\dir/b.hpp)"}));
}

TEST(DepfileTest, KeepsABackslashImmediatelyBeforeAnEscapedSpace) {
    const auto dependencies = parse_depfile(R"(a.o: a.cpp include/a\\\ b.hpp)", "/project");

    EXPECT_EQ(dependencies,
              (std::vector<path>{"/project/a.cpp", R"(/project/include/a\ b.hpp)"}));
}

TEST(DepfileTest, RejectsMissingTargetOrPrerequisites) {
    EXPECT_THROW((void)parse_depfile("main.cpp include/top.hpp\n", "/project"),
                 std::invalid_argument);
    EXPECT_THROW((void)parse_depfile(" : main.cpp\n", "/project"), std::invalid_argument);
    EXPECT_THROW((void)parse_depfile("main.o:\n", "/project"), std::invalid_argument);
}

}  // namespace
}  // namespace buildflow
