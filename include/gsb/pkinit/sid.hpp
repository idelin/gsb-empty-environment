// Windows security identifier (SID) binary structure and SDDL string format
// ([MS-DTYP] 2.4.2). The strong mapping extension embeds the directory
// account's immutable objectSid; this module normalizes both wire forms so
// that comparison is exact and canonical.
#pragma once

#include "gsb/pkinit/der.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace gsb::pkinit {

struct Sid {
    std::uint8_t revision = 1;
    std::uint64_t authority = 0;          // 48-bit identifier authority.
    std::vector<std::uint32_t> sub_authorities;  // Wire order (little-endian DWORDs).
    std::string canonical;                // e.g. S-1-5-21-111-222-333-500
};

// Parses the raw Windows SID binary (the AD objectSid attribute / the bytes
// carried inside the NTDS_CA_SECURITY_EXT OCTET STRING). Returns nullopt when
// the structure is invalid or truncated.
std::optional<Sid> parseSidBinary(der::ByteView bytes);

// Parses an SDDL canonical string such as "S-1-5-21-111-222-333-500".
// Accepts surrounding whitespace and a lowercase "s-" prefix.
std::optional<Sid> parseSidString(const std::string& text);

std::string sidToCanonical(const Sid& sid);

// Converts an SDDL SID string to the Windows binary wire form.
std::optional<der::Bytes> sidStringToBinary(const std::string& text);

// Returns the canonical SDDL form of a SID string, or the trimmed input when
// it cannot be parsed (callers treat an unparsable account SID as a policy
// configuration error).
std::string canonicalSidOrRaw(const std::string& text);

// Exact canonical equality of two SDDL SID strings.
bool sameSidString(const std::string& a, const std::string& b);

// Convenience: canonical string from raw SID bytes, empty if invalid.
std::string sidBinaryToCanonical(der::ByteView bytes);

}  // namespace gsb::pkinit
