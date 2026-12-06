#include "cache/object_store.hpp"

#include "cache/sha256.hpp"

#include <array>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <sys/file.h>
#include <unistd.h>

namespace buildflow {
namespace fs = std::filesystem;
namespace {

constexpr std::size_t key_length = 64;

// Private staging on the target filesystem keeps the final rename atomic.
class StagedFile {
public:
    explicit StagedFile(const fs::path& parent)
        : directory_((parent / ".buildflow-XXXXXX").string()) {
        if (!::mkdtemp(directory_.data()))
            throw std::system_error(errno, std::generic_category(), "create staging directory " + directory_);
    }

    StagedFile(const StagedFile&) = delete;
    StagedFile& operator=(const StagedFile&) = delete;
    ~StagedFile() {
        std::error_code ignored;
        fs::remove_all(directory_, ignored);
    }

    fs::path file() const { return fs::path(directory_) / "data"; }

private:
    std::string directory_;
};

// Independent publishers lock the shard only while checking or replacing the current entry.
class PublishLock {
public:
    explicit PublishLock(const fs::path& shard) {
        fd_ = ::open(shard.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd_ < 0) throw std::system_error(errno, std::generic_category(), "open shard " + shard.string());
        while (::flock(fd_, LOCK_EX) < 0) {
            const int error = errno;
            if (error == EINTR) continue;
            ::close(fd_);
            throw std::system_error(error, std::generic_category(), "lock shard " + shard.string());
        }
    }

    PublishLock(const PublishLock&) = delete;
    PublishLock& operator=(const PublishLock&) = delete;
    ~PublishLock() { ::close(fd_); }

private:
    int fd_;
};

struct Entry {
    std::ifstream input;
    Digest digest;
};

std::optional<Entry> open_entry(const fs::path& path, std::string_view key) {
    if (!fs::is_regular_file(fs::symlink_status(path))) return std::nullopt;
    Entry entry{std::ifstream(path, std::ios::binary), {}};
    if (!entry.input) throw std::ios_base::failure("cannot open cache entry " + path.string());
    std::array<char, key_length> stored_key;
    if (!entry.input.read(stored_key.data(), stored_key.size()) ||
        std::string_view(stored_key.data(), stored_key.size()) != key ||
        !entry.input.read(reinterpret_cast<char*>(entry.digest.data()), entry.digest.size())) {
        if (entry.input.bad()) throw std::ios_base::failure("cannot read cache entry " + path.string());
        return std::nullopt;
    }
    return entry;
}

void close_staged(std::ofstream& output, const fs::path& path) {
    output.close();
    if (!output) throw std::runtime_error("could not finish writing " + path.string());
}

}  // namespace

ObjectStore::ObjectStore(const fs::path& root) : root_(fs::absolute(root) / "v1") {}

fs::path ObjectStore::entry_path(std::string_view key) const {
    if (key.size() != key_length || key.find_first_not_of("0123456789abcdef") != key.npos)
        throw std::invalid_argument("cache key must contain 64 lowercase hex digits");
    return root_ / key.substr(0, 2) / key.substr(2);
}

void ObjectStore::put(std::string_view key, const fs::path& object) const {
    const auto path = entry_path(key);
    if (!fs::is_regular_file(object))
        throw std::runtime_error("expected a regular object file: " + object.string());
    std::ifstream input(object, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open object " + object.string());
    fs::create_directories(path.parent_path());
    StagedFile staged(path.parent_path());
    std::ofstream output(staged.file(), std::ios::binary);
    // Reserve the digest field so the source can be copied and hashed in a single pass.
    output.write(key.data(), key.size());
    Digest placeholder{};
    output.write(reinterpret_cast<const char*>(placeholder.data()), placeholder.size());
    const auto digest = copy_and_hash(input, &output);
    if (!digest) throw std::runtime_error("cannot read object " + object.string());
    output.seekp(key_length);
    output.write(reinterpret_cast<const char*>(digest->data()), digest->size());
    close_staged(output, staged.file());

    PublishLock lock(path.parent_path());
    auto old = open_entry(path, key);
    if (old) {
        const auto existing = copy_and_hash(old->input, nullptr);
        if (!existing) throw std::ios_base::failure("cannot verify cache entry " + path.string());
        if (*existing == old->digest) {
            if (*existing != *digest)
                throw std::runtime_error("conflicting objects for cache key " + std::string(key));
            return;
        }
    }
    fs::rename(staged.file(), path);
}

bool ObjectStore::restore(std::string_view key, const fs::path& destination) const {
    std::optional<Entry> entry;
    try {
        entry = open_entry(entry_path(key), key);
    } catch (const std::system_error&) {
        return false;
    }
    if (!entry) return false;
    StagedFile staged(destination.parent_path());
    std::ofstream output(staged.file(), std::ios::binary);
    if (!output) throw std::runtime_error("cannot stage output for " + destination.string());
    if (copy_and_hash(entry->input, &output) != entry->digest) return false;
    close_staged(output, staged.file());
    fs::rename(staged.file(), destination);
    return true;
}

}  // namespace buildflow
