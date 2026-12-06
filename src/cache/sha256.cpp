#include "cache/sha256.hpp"

#include <openssl/evp.h>

#include <istream>
#include <memory>
#include <ostream>
#include <stdexcept>

namespace buildflow {

std::optional<Digest> copy_and_hash(std::istream& input, std::ostream* output) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1)
        throw std::runtime_error("cannot initialize SHA-256");
    std::array<char, 65536> bytes;
    while (input) {
        input.read(bytes.data(), bytes.size());
        const auto count = input.gcount();
        if (count == 0) break;
        if (EVP_DigestUpdate(ctx.get(), bytes.data(), count) != 1)
            throw std::runtime_error("cannot update SHA-256");
        if (output && !output->write(bytes.data(), count))
            throw std::runtime_error("cannot write staged object");
    }
    if (input.bad() || !input.eof()) return std::nullopt;
    Digest digest;
    if (EVP_DigestFinal_ex(ctx.get(), digest.data(), nullptr) != 1)
        throw std::runtime_error("cannot finish SHA-256");
    return digest;
}

}  // namespace buildflow
