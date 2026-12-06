#pragma once

#include <array>
#include <iosfwd>
#include <optional>

namespace buildflow {

using Digest = std::array<unsigned char, 32>;

// Hash exactly the bytes copied. A read failure returns an empty result.
std::optional<Digest> copy_and_hash(std::istream& input, std::ostream* output);

}  // namespace buildflow
