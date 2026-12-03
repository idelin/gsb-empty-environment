#ifndef CV2X_VERIFIER_HPP
#define CV2X_VERIFIER_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "cv2x/1609dot2.hpp"
#include "cv2x/crypto.hpp"

namespace cv2x {

// HashedId8 is defined as the last eight octets of SHA-256 over the complete
// COER-encoded CertificateBase (including its OER preamble).
Result<HashedId8> computeHashedId8(const Certificate& certificate,
                                   const Sha256Fn& sha256);

class CertificateStore {
public:
    explicit CertificateStore(Sha256Fn sha256);

    bool add(const Certificate& certificate, Diagnostic* error = nullptr);
    bool addTrustedRoot(const Certificate& certificate,
                        Diagnostic* error = nullptr);
    void addTrustedRoot(const HashedId8& id);

    bool contains(const HashedId8& id) const;
    bool isTrusted(const HashedId8& id) const;
    const Certificate* find(const HashedId8& id) const;

    std::size_t size() const noexcept { return certificates_.size(); }
    bool hasSha256() const noexcept { return static_cast<bool>(sha256_); }

private:
    Sha256Fn sha256_;
    std::unordered_map<HashedId8, Certificate> certificates_;
    std::unordered_set<HashedId8> trustedRoots_;
};

// A host may load entries from any CRL format it supports.  This store only
// performs the revocation decision; signature and freshness checks on the CRL
// itself remain the host's responsibility.
class RevocationList {
public:
    void revoke(const HashedId8& id) { revoked_.insert(id); }
    bool revoke(const Certificate& certificate, const Sha256Fn& sha256,
                Diagnostic* error = nullptr);
    bool isRevoked(const HashedId8& id) const { return revoked_.count(id) != 0; }
    std::size_t size() const noexcept { return revoked_.size(); }
    void clear() { revoked_.clear(); }

private:
    std::unordered_set<HashedId8> revoked_;
};

struct VerificationResult {
    bool ok = false;
    std::vector<Diagnostic> failures;
    std::vector<HashedId8> chain; // leaf first, trust anchor last

    const Diagnostic* firstFailure() const noexcept {
        return failures.empty() ? nullptr : &failures.front();
    }
    bool has(ErrorCode code) const noexcept;
};

struct VerificationOptions {
    const CertificateStore* store = nullptr;
    const RevocationList* revocation = nullptr;

    // Current time expressed in microseconds since the 2004-01-01 TAI epoch
    // (the Time64 unit).  Use nowSeconds() for a convenient conversion.
    std::uint64_t nowMicroseconds = 0;

    // SSP claimed by the application layer for this PSID.  A claim is
    // authorized only by an explicit matching appPermissions entry.
    std::optional<ServiceSpecificPermissions> messageSsp;

    bool requireGenerationTime = true;
    bool requireGenerationLocation = true;

    std::size_t maxChainLength = 16;

    // Trust anchors are trusted by configuration; the default does not spend
    // time re-verifying a self-signature on the anchor.  Set true if the host
    // also wants the anchor's self-signature checked.
    bool verifyRootSelfSignature = false;

    static std::uint64_t nowSeconds(std::uint32_t tai2004Seconds) noexcept {
        return static_cast<std::uint64_t>(tai2004Seconds) * 1000000ULL;
    }
};

class Verifier {
public:
    explicit Verifier(CryptoProvider crypto);

    VerificationResult verify(const Ieee1609Dot2Data& data,
                              const VerificationOptions& options) const;
    VerificationResult verify(const SignedData& data,
                              const VerificationOptions& options) const;

    const CryptoProvider& crypto() const noexcept { return crypto_; }

private:
    CryptoProvider crypto_;
};

} // namespace cv2x

#endif // CV2X_VERIFIER_HPP
