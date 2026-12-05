#ifndef CMP_CRYPTO_HPP
#define CMP_CRYPTO_HPP

#include "cmp/cmp.hpp"

namespace cmp::detail {

int digestStrengthRank(HashAlgorithm algorithm) noexcept;
int protectionDigestRank(HashAlgorithm algorithm) noexcept;
std::optional<HashAlgorithm> digestAlgorithmFromOid(const std::string& oid) noexcept;
bool isHmacOid(const std::string& oid, HashAlgorithm& algorithm) noexcept;
bool isWeakSignatureOid(const std::string& oid) noexcept;
bool isKnownStrongSignatureOid(const std::string& oid) noexcept;

} // namespace cmp::detail

#endif
