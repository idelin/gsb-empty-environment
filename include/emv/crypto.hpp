#pragma once

#include "emv/types.hpp"

#include <cstdint>
#include <functional>

namespace emv {

enum class HashAlgorithm : std::uint8_t {
    Sha1 = 0x01,
    Sha256 = 0x02
};

std::size_t hash_length(HashAlgorithm algorithm) noexcept;

struct RsaPublicKey {
    Bytes modulus;
    Bytes exponent;
};

using HashFunction =
    std::function<Bytes(HashAlgorithm, const Bytes&)>;

using RsaRecoverFunction =
    std::function<Bytes(const RsaPublicKey&, const Bytes& signature)>;

Result<Bytes> invoke_hash(const HashFunction& hash,
                          HashAlgorithm algorithm,
                          const Bytes& input);

Result<Bytes> invoke_recovery(const RsaRecoverFunction& recover,
                              const RsaPublicKey& key,
                              const Bytes& signature);

}  // namespace emv
