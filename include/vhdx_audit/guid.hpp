#ifndef VHDX_AUDIT_GUID_HPP
#define VHDX_AUDIT_GUID_HPP

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace vhdx_audit {

// A 128-bit GUID stored in the on-disk Windows binary layout:
// Data1 (u32 LE) | Data2 (u16 LE) | Data3 (u16 LE) | Data4 (8 raw bytes).
// Comparing two Guid values therefore compares the raw bytes found in the
// VHDX structures directly.
struct Guid {
    std::array<std::uint8_t, 16> bytes{};

    bool isZero() const noexcept;
    bool operator==(const Guid& other) const noexcept;
    bool operator!=(const Guid& other) const noexcept;

    // Parses a canonical "XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX" string and
    // encodes it into the on-disk layout. Returns a zero GUID on malformed
    // input (callers that need strict validation should use parseStrict).
    static Guid parse(std::string_view canonical);
    static bool parseStrict(std::string_view canonical, Guid& out);

    // Canonical dotted? no: canonical brace-free hyphenated representation.
    std::string toString() const;
};

// Well-known VHDX region GUIDs (MS-VHDX section 2.2).
inline const Guid& guidBatRegion() {
    static const Guid guid = Guid::parse("2DC27766-F623-4200-9D64-115E9BFD4A08");
    return guid;
}

inline const Guid& guidMetadataRegion() {
    static const Guid guid = Guid::parse("8B7CA206-4790-4B9A-B8FE-575F050F886E");
    return guid;
}

// Well-known metadata item GUIDs (MS-VHDX section 2.6.2 / Known Metadata).
inline const Guid& guidFileParameters() {
    static const Guid guid = Guid::parse("CAA16737-FA36-4D43-B3B6-33F0AA44E76B");
    return guid;
}

// Legacy File Parameters GUID used by older VHDX tooling; accepted as an
// alias so images produced by older generators are still audited.
inline const Guid& guidFileParametersLegacy() {
    static const Guid guid = Guid::parse("CA2A1BBE-5F07-4634-9A60-3B22699054F1");
    return guid;
}

inline const Guid& guidVirtualDiskSize() {
    static const Guid guid = Guid::parse("2FA54224-CD1B-4876-B211-5DBED83BF4B8");
    return guid;
}

inline const Guid& guidVirtualDiskId() {
    static const Guid guid = Guid::parse("BECA12AB-B2E6-4523-93EF-C309E000C746");
    return guid;
}

inline const Guid& guidLogicalSectorSize() {
    static const Guid guid = Guid::parse("8141BF1D-A96F-4709-BA47-F233A8FAAB5F");
    return guid;
}

inline const Guid& guidPhysicalSectorSize() {
    static const Guid guid = Guid::parse("CDA348C7-445D-4471-9CC9-E9885251C556");
    return guid;
}

inline const Guid& guidParentLocator() {
    static const Guid guid = Guid::parse("1037A601-015D-489D-BC04-0E2699E6F44E");
    return guid;
}

// VHDX parent-locator type GUID (MS-VHDX 2.6.2.6.3).
inline const Guid& guidVhdxParentLocatorType() {
    static const Guid guid = Guid::parse("B04AEFB7-D19E-4A81-B789-25B8E9445913");
    return guid;
}

}  // namespace vhdx_audit

#endif  // VHDX_AUDIT_GUID_HPP
