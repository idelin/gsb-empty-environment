#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace msixaudit {

// Non-owning view over immutable bytes. The caller guarantees that the
// referenced storage remains alive for the duration of the audit call.
struct ByteView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    ByteView() = default;
    ByteView(const std::uint8_t* bytes, std::size_t count) : data(bytes), size(count) {}

    template <typename Allocator>
    explicit ByteView(const std::vector<std::uint8_t, Allocator>& bytes)
        : data(bytes.data()), size(bytes.size()) {}

    const std::uint8_t* begin() const { return data == nullptr ? empty_byte() : data; }
    const std::uint8_t* end() const {
        return data == nullptr ? empty_byte() : data + size;
    }
    bool empty() const { return size == 0; }

private:
    static const std::uint8_t* empty_byte() {
        static const std::uint8_t value = 0;
        return &value;
    }
};

struct Issue {
    std::string code;
    std::string detail;
};

// Context handed to the caller-provided cryptographic verifier. The verifier
// must authenticate the PKCS#7 SignedData and, when required by policy, the
// signer certificate chain. The library deliberately performs no crypto
// beyond hashing so that trust policy and crypto providers remain injectable.
struct SignatureView {
    ByteView p7x;                 // Full AppxSignature.p7x, including PKCX.
    ByteView content_info_der;    // DER ContentInfo after the PKCX magic.
    ByteView signed_content_der;  // SpcIndirectDataContent DER.
    ByteView signature_value;     // SignerInfo encryptedDigest OCTET STRING.
    ByteView signer_certificate;  // First embedded certificate DER, if present.
};

// Return true only after the SignedData signature has been cryptographically
// verified against the claimed signer. `reason` is reported on rejection.
using SignatureVerifier =
    std::function<bool(const SignatureView& signature, std::string& reason)>;

struct AuditOptions {
    // A package is not admitted unless all four digest bindings are present.
    bool require_block_map = true;
    bool require_signature = true;

    // Maximum bytes produced by inflating one entry. This bounds decompression
    // bombs independently of the declared uncompressed size.
    std::size_t max_inflated_entry_bytes = 512U * 1024U * 1024U;

    // Maximum total inflated bytes across all entries.
    std::size_t max_total_inflated_bytes = 1024U * 1024U * 1024U;

    // Required when require_signature is true. The callback receives the raw
    // SignedData and must perform real signature/certificate verification.
    SignatureVerifier verify_signature;
};

struct AuditReport {
    std::vector<Issue> errors;
    std::vector<Issue> warnings;

    std::size_t zip_entry_count = 0;
    std::size_t block_map_file_count = 0;
    std::size_t block_count = 0;
    std::string block_map_hash_method;
    bool signature_verified = false;

    bool ok() const { return errors.empty(); }
};

// Performs the complete static audit. This function never throws for malformed
// input; all findings are returned in the report.
AuditReport audit_package(ByteView package, const AuditOptions& options);

// Convenience overload for callers that keep mutable byte buffers.
template <typename Allocator>
AuditReport audit_package(const std::vector<std::uint8_t, Allocator>& package,
                          const AuditOptions& options) {
    return audit_package(ByteView(package.data(), package.size()), options);
}

// Exposed primitives used by embedding applications and tests.
std::vector<std::uint8_t> sha256(ByteView data);
std::vector<std::uint8_t> sha384(ByteView data);
std::vector<std::uint8_t> sha512(ByteView data);
std::vector<std::uint8_t> inflate_raw(ByteView compressed, std::size_t max_output);

}  // namespace msixaudit
