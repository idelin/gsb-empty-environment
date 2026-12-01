#pragma once

#include "peauth/pe.hpp"
#include "peauth/sha256.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace peauth {

// Hardening switches. `enableCertPaddingCheck` mirrors the Windows
// EnableCertPaddingCheck registry behaviour for CVE-2013-3900: it enforces the
// WIN_CERTIFICATE/DER length bound and canonical 8-byte alignment padding.
// The "certificate table must end at EOF" check is always enforced because the
// Authenticode attribute certificate table is the physical tail of a PE.
struct VerifyOptions {
    bool enableCertPaddingCheck = true;
};

struct AuthenticodeReport {
    ErrorCode error = ErrorCode::Ok;
    bool signed_pe = false;
    bool digest_verified = false;
    std::string digest_algorithm_oid;  // dotted OID of the declared DigestInfo hash
    Sha256::Digest computed_digest{};
    Sha256::Digest declared_digest{};
    std::size_t certificate_offset = 0;
    std::size_t certificate_table_length = 0;
    std::size_t pkcs7_der_length = 0;
    std::size_t cert_padding_bytes = 0;
};

// Recompute the Microsoft Authenticode PE image SHA-256 over the raw byte
// stream using the strict segment/section ordering rules. `pe` must come from
// a successful parsePe() of the same buffer.
Sha256::Digest computeAuthenticodeSha256(const std::uint8_t* data, std::size_t size,
                                         const PeInfo& pe);

// Full offline verification: strict PE parse -> Authenticode SHA-256 rebuild ->
// WIN_CERTIFICATE/PKCS#7 structural and CVE-2013-3900 checks -> constant-time
// digest comparison against SpcIndirectDataContent.
AuthenticodeReport verifyAuthenticode(const std::uint8_t* data, std::size_t size,
                                      const VerifyOptions& options = {});
AuthenticodeReport verifyAuthenticode(const std::vector<std::uint8_t>& file,
                                      const VerifyOptions& options = {});

// Parse and harden the attribute certificate table described by `pe`, extract
// the declared SHA-256 digest into `report`. Returns Ok when a SHA-256
// SpcIndirectDataContent digest was extracted (digest comparison is done by the
// caller / verifyAuthenticode).
ErrorCode inspectAttributeCertificate(const std::uint8_t* data, std::size_t size,
                                      const PeInfo& pe,
                                      const VerifyOptions& options,
                                      AuthenticodeReport& report);

}  // namespace peauth
