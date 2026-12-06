#pragma once

#include <filesystem>
#include <string_view>
#include <vector>

namespace buildflow {

// Read the first rule emitted by GCC. Resolve relative dependencies from the compiler's directory.
[[nodiscard]] std::vector<std::filesystem::path> parse_depfile(
    std::string_view contents, const std::filesystem::path& directory);

}  // namespace buildflow
