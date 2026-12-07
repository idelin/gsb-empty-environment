#include "nfcsec/crypto.hpp"
#include "nfcsec/error.hpp"

#include <cstring>

namespace nfcsec {

namespace {

constexpr std::size_t kBlockSize = 64;  // SHA-256 compression block
constexpr std::uint8_t kIPad = 0x36;
constexpr std::uint8_t kOPad = 0x5C;

}  // namespace

Bytes hmac_sha256(const Bytes& key, const Bytes& message) {
    return hmac_sha256(key, message.data(), message.size());
}

Bytes hmac_sha256(const Bytes& key, const std::uint8_t* message,
                  std::size_t message_length) {
    Bytes normalized_key = key;
    if (normalized_key.size() > kBlockSize) {
        normalized_key = sha256(normalized_key);
    }
    normalized_key.resize(kBlockSize, 0);

    Bytes inner_pad(kBlockSize);
    Bytes outer_pad(kBlockSize);
    for (std::size_t i = 0; i < kBlockSize; ++i) {
        inner_pad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ kIPad);
        outer_pad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ kOPad);
    }

    Sha256 inner;
    inner.update(inner_pad.data(), inner_pad.size());
    inner.update(message, message_length);
    Bytes inner_digest = inner.finalize();

    Sha256 outer;
    outer.update(outer_pad.data(), outer_pad.size());
    outer.update(inner_digest);
    return outer.finalize();
}

Bytes hkdf_extract(const Bytes& salt, const Bytes& input_key_material) {
    // RFC 5869: if salt is empty it is replaced by HashLen zeros.
    Bytes effective_salt = salt;
    if (effective_salt.empty()) {
        effective_salt.assign(SHA256_DIGEST_LEN, 0);
    }
    return hmac_sha256(effective_salt, input_key_material);
}

Bytes hkdf_expand(const Bytes& pseudo_random_key, const Bytes& info,
                  std::size_t output_length) {
    if (pseudo_random_key.size() != SHA256_DIGEST_LEN) {
        fail(ErrorCode::CryptoError,
             "HKDF-Expand requires a 32-byte PRK from HKDF-Extract");
    }
    if (output_length > 255 * SHA256_DIGEST_LEN) {
        fail(ErrorCode::CryptoError, "HKDF-Expand output too large");
    }

    Bytes output;
    output.reserve(output_length);
    Bytes previous;
    std::uint8_t counter = 1;
    while (output.size() < output_length) {
        Bytes input;
        input.reserve(previous.size() + info.size() + 1);
        append_bytes(input, previous);
        append_bytes(input, info);
        input.push_back(counter);
        Bytes block = hmac_sha256(pseudo_random_key, input);
        std::size_t take = output_length - output.size();
        if (take > block.size()) take = block.size();
        output.insert(output.end(), block.begin(), block.begin() + take);
        previous = std::move(block);
        ++counter;
    }
    return output;
}

}  // namespace nfcsec
