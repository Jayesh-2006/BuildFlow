#include "scanner/depfile.hpp"

#include <stdexcept>
#include <string>

namespace buildflow {
namespace {

bool is_space(char character) {
    return character == ' ' || character == '\t';
}

std::size_t dependency_start(std::string_view contents) {
    for (std::size_t index = 0; index < contents.size(); ++index) {
        const char character = contents[index];
        if (character == ':') {
            if (contents.substr(0, index).find_first_not_of(" \t") == std::string_view::npos) {
                break;
            }
            return index + 1;
        }
        if (character == '\\' && index + 1 < contents.size()) {
            ++index;
        } else if (character == '\n' || character == '\r' || character == '#') {
            break;
        }
    }
    throw std::invalid_argument("depfile is missing a target and rule separator");
}

}  // namespace

std::vector<std::filesystem::path> parse_depfile(std::string_view contents,
                                                const std::filesystem::path& directory) {
    std::vector<std::filesystem::path> dependencies;
    std::string filename;
    const auto finish_filename = [&] {
        if (!filename.empty()) {
            dependencies.push_back(directory / filename);
            filename.clear();
        }
    };

    std::size_t index = dependency_start(contents);
    while (index < contents.size()) {
        const char character = contents[index++];
        if (is_space(character)) {
            finish_filename();
        } else if (character == '\n' || character == '\r' || character == '#') {
            // GCC may append phony rules for each header when -MP is present.
            break;
        } else if (character == '$') {
            if (index == contents.size() || contents[index++] != '$') {
                throw std::invalid_argument("depfile contains an unescaped dollar sign");
            }
            filename += '$';
        } else if (character == '\\') {
            std::size_t count = 1;
            while (index < contents.size() && contents[index] == '\\') {
                ++count;
                ++index;
            }
            if (index == contents.size()) {
                filename.append(count, '\\');
                break;
            }

            const char next = contents[index];
            if (is_space(next)) {
                // GCC doubles preceding backslashes when quoting a space inside a filename.
                filename.append(count / 2, '\\');
                if (count % 2 != 0) {
                    filename += next;
                    ++index;
                }
            } else if (next == '#' || next == ':') {
                filename.append(count - 1, '\\');
                filename += next;
                ++index;
            } else if (next == '\n' || (next == '\r' && contents.substr(index, 2) == "\r\n")) {
                filename.append(count - 1, '\\');
                finish_filename();
                index += next == '\n' ? 1 : 2;
            } else {
                filename.append(count, '\\');
            }
        } else {
            filename += character;
        }
    }
    finish_filename();
    if (dependencies.empty()) {
        throw std::invalid_argument("depfile rule has no source or header dependencies");
    }
    return dependencies;
}

}  // namespace buildflow
