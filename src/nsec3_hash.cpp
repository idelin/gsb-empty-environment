#include "dnssec/nsec3_hash.hpp"

#include "dnssec/base32hex.hpp"
#include "dnssec/sha1.hpp"

namespace dnssec {

Result<Nsec3Hash> nsec3_hash(const WireName& qname,
                            std::uint16_t iterations,
                            const std::vector<std::uint8_t>& salt) {
    if (iterations > kMaxIterations) {
        return Result<Nsec3Hash>::failure(ErrorCode::kIterationsTooHigh);
    }

    const std::vector<std::uint8_t> wire = qname.to_wire();
    std::vector<std::uint8_t> material;
    material.reserve(wire.size() + salt.size());

    // x = H(x), then for i = 1..k: x = H(x + salt).
    Nsec3Hash digest = Sha1::hash(wire);
    for (std::uint16_t i = 0; i < iterations; ++i) {
        material.clear();
        material.insert(material.end(), digest.begin(), digest.end());
        material.insert(material.end(), salt.begin(), salt.end());
        digest = Sha1::hash(material);
    }

    return Result<Nsec3Hash>::success(digest);
}

Result<std::string> nsec3_hash_encoded(const WireName& qname,
                                       std::uint16_t iterations,
                                       const std::vector<std::uint8_t>& salt) {
    Result<Nsec3Hash> digest = nsec3_hash(qname, iterations, salt);
    if (!digest) {
        return Result<std::string>::failure(digest.error());
    }
    return base32_hex_encode(digest.value().data(), digest.value().size());
}

bool nsec3_covers(const Nsec3Hash& owner,
                  const Nsec3Hash& next,
                  const Nsec3Hash& target) {
    if (owner < next) {
        // Ordinary ascending interval: (owner, next).
        return owner < target && target < next;
    }
    if (next < owner) {
        // Wrap-around interval: everything outside [next, owner].
        return (owner < target) || (target < next);
    }
    // owner == next means the interval covers the entire ring except the
    // single owner point itself.
    return target != owner;
}

bool nsec3_record_covers(const Nsec3Record& record, const Nsec3Hash& target) {
    return nsec3_covers(record.owner, record.rdata.next_hashed_owner(), target);
}

}  // namespace dnssec
