#pragma once

#include <filesystem>
#include <string_view>

namespace buildflow {

// The caller supplies a lowercase SHA-256 compile key and a stable compiled object.
// The store verifies the bytes. The caller decides whether the key covers the build inputs.
class ObjectStore {
public:
    explicit ObjectStore(const std::filesystem::path& root);

    // A different object for an existing valid key is a conflict and throws.
    void put(std::string_view key, const std::filesystem::path& object) const;

    // A missing or damaged entry returns false. Destination I/O failures throw.
    bool restore(std::string_view key, const std::filesystem::path& destination) const;

private:
    std::filesystem::path root_;
    std::filesystem::path entry_path(std::string_view key) const;
};

}  // namespace buildflow
