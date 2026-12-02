// CHUID (Card Holder Unique Identifier, PIV tag 0x53) parsing and binding.
#pragma once

#include "pivguard/ber_tlv.hpp"
#include "pivguard/crypto.hpp"
#include "pivguard/fascn.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace pivguard {

// PIV CHUID inner tags (inside the 0x53 data object).
constexpr std::uint32_t kTagChuid = 0x53;
constexpr std::uint32_t kTagFascn = 0x30;
constexpr std::uint32_t kTagGuid = 0x34;
constexpr std::uint32_t kTagExpiry = 0x35;
constexpr std::uint32_t kTagChuidSignature = 0x3E;

constexpr std::size_t kGuidLength = 16;
constexpr std::size_t kExpiryLength = 8;

// Parsed and (optionally) verified CHUID. Owns all byte buffers so it can be
// stored by a session/cache layer.
struct ChuidDocument {
    Bytes rawChuidTlv;            // complete 0x53 TLV as received
    Bytes fascnBytes;             // tag 30 value, exactly 25 bytes
    FascnInfo fascn;               // decoded/validated FASC-N
    Bytes guid;                    // tag 34 value, exactly 16 bytes
    std::string expiryAscii;       // tag 35 value, 8 ASCII chars YYYYMMDD
    std::uint32_t expiryYyyymmdd = 0;
    Bytes signature;               // tag 3E value

    // Canonical signed region: encodeTlv(30,fascn) + encodeTlv(34,guid) +
    // encodeTlv(35,expiryAscii) in fixed tag order. Excludes 3E.
    Bytes canonicalSignedRegion;

    // All direct children of 0x53 (including optional/unknown tags).
    std::vector<BerTlvNode> fields;

    // Decoded FASC-N field slices from the canonical 40-character profile.
    std::string agencyCode;
    std::string systemCode;
    std::string credentialNumber;
};

// Structural parse only: strict BER, critical field presence/uniqueness/order,
// FASC-N parity/sentinel/LRC, GUID width and expiry date syntax. Does NOT check
// expiration against a clock and does NOT verify the 3E signature.
VerifyResult parseChuid(const Bytes& chuidTlv, ChuidDocument& document);

// Full CHUID verification: parseChuid + not-expired against `todayYyyymmdd`
// (0 => system clock) + caller-injected 3E signature verification over the
// canonical signed region. On success `document` (when non-null) is populated.
VerifyResult verifyChuid(const Bytes& chuidTlv,
                         const ChuidSignatureVerifier& signatureVerifier,
                         std::uint32_t todayYyyymmdd,
                         ChuidDocument* document = nullptr);

// Verify an already-parsed document's expiry and signature.
VerifyResult verifyChuidDocument(const ChuidDocument& document,
                                 const ChuidSignatureVerifier& signatureVerifier,
                                 std::uint32_t todayYyyymmdd);

// Build the canonical signed region for the three identity fields.
Bytes buildChuidSignedRegion(const Bytes& fascn25, const Bytes& guid16,
                             const std::string& expiryYyyymmddAscii);

}  // namespace pivguard
