#pragma once

#include "rot_verify/manifest.hpp"
#include "rot_verify/sha384.hpp"
#include "rot_verify/span.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

namespace rot_verify {

// Fuse-backed revocation bitmap for signing public-key slots. A set bit means
// the corresponding key id has been revoked by OTP熔断器 and must not sign
// an admitted image.
class RevocationBitmap {
public:
    static constexpr uint32_t kDefaultSlots = 256;

    explicit RevocationBitmap(uint32_t slots = kDefaultSlots)
        : words_((static_cast<std::size_t>(slots) + 63u) / 64u, 0),
          slots_(slots) {}

    void revoke(uint32_t key_id) {
        if (key_id < slots_) {
            words_[key_id / 64u] |= uint64_t{1} << (key_id % 64u);
        }
    }

    bool key_id_in_range(uint32_t key_id) const noexcept {
        return key_id < slots_;
    }

    bool is_revoked(uint32_t key_id) const noexcept {
        if (!key_id_in_range(key_id)) {
            return false;
        }
        return (words_[key_id / 64u] >> (key_id % 64u)) & uint64_t{1};
    }

    uint32_t slots() const noexcept { return slots_; }

    const std::vector<uint64_t>& words() const noexcept { return words_; }

    static RevocationBitmap from_words(std::vector<uint64_t> words,
                                       uint32_t slots) {
        RevocationBitmap bitmap(slots);
        bitmap.words_ = std::move(words);
        return bitmap;
    }

private:
    std::vector<uint64_t> words_;
    uint32_t slots_;
};

// Host-provided OTP/fuse policy for one boot chain arbitration.
struct OtpPolicy {
    // Current silicon lifecycle decoded from OTP.
    Lifecycle lifecycle = Lifecycle::Prod;

    // Monotonic anti-rollback baseline per stage, indexed by StageKind.
    // A manifest security_version below the matching baseline is rejected.
    std::array<uint32_t, 3> min_security_version{{0, 0, 0}};

    // Revoked signing-key bitmap fused in OTP.
    RevocationBitmap revoked_keys{RevocationBitmap::kDefaultSlots};

    // When true, security_version must be non-decreasing along the load order
    // (blocks cross-stage version downgrade).
    bool enforce_chain_sv_monotonic = true;

    uint32_t min_security_version_for(StageKind stage) const noexcept {
        return min_security_version[static_cast<std::size_t>(stage)];
    }

    void set_min_security_version(StageKind stage, uint32_t version) noexcept {
        min_security_version[static_cast<std::size_t>(stage)] = version;
    }
};

// Host crypto seam. The library never links a crypto provider: the admission
// host wires its SHA-384 (e.g. hardware/OpenSSL/mbedTLS) and asymmetric
// signature verification (RSA/ECDSA/...) implementations here.
//
// Sha384Fn receives the bytes to hash and writes the 48-byte digest; it
// returns false on a host-side crypto failure.
using Sha384Fn = std::function<bool(ByteSpan data, Digest48& digest)>;

// VerifySignatureFn checks an asymmetric signature over the 48-byte manifest
// digest for the given key id. Returns true only when the signature is valid
// for the digest and the key currently trusted by the host.
using VerifySignatureFn =
    std::function<bool(uint32_t key_id, ByteSpan digest, ByteSpan signature)>;

struct HostCallbacks {
    Sha384Fn sha384;
    VerifySignatureFn verify_signature;
};

// Adapts the bundled zero-dependency SHA-384 to the Sha384Fn seam.
bool bundled_sha384_callback(ByteSpan data, Digest48& digest);

}  // namespace rot_verify
