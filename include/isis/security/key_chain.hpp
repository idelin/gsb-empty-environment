#pragma once

#include "isis/security/bytes.hpp"
#include "isis/security/crypto.hpp"

#include <cstdint>
#include <vector>

namespace isis::security {

struct KeyEntry {
    std::uint16_t key_id = 0;
    HashAlgorithm algorithm = HashAlgorithm::Sha256;
    Bytes key;
    TimePoint valid_from = TimePoint::min();
    TimePoint valid_until = TimePoint::max();
};

enum class KeyLookupStatus : std::uint8_t {
    Found,
    Unknown,
    NotYetValid,
    Expired,
};

struct KeyLookupResult {
    const KeyEntry* entry = nullptr;
    KeyLookupStatus status = KeyLookupStatus::Unknown;
};

class KeyChain {
public:
    KeyChain() = default;
    explicit KeyChain(std::vector<KeyEntry> entries);

    void add(KeyEntry entry);
    void clear() noexcept;

    // Validity is [valid_from, valid_until).  If multiple valid entries share
    // a key ID, the entry with the newest valid_from wins.
    KeyLookupResult lookup(std::uint16_t key_id, TimePoint now) const noexcept;

    // Selects the newest currently-valid key for outbound signing.
    const KeyEntry* newest_active(TimePoint now) const noexcept;

    const std::vector<KeyEntry>& entries() const noexcept;
    std::size_t size() const noexcept;

private:
    std::vector<KeyEntry> entries_;
};

} // namespace isis::security
