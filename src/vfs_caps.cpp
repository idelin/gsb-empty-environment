#include "capaudit/vfs_caps.hpp"

#include <stdexcept>

namespace capaudit {

namespace {

// Bits 0..CAP_LAST_CAP (40) are valid; everything from CAP_COUNT upward is not
// part of the supported policy surface and is rejected in strict mode.
constexpr CapSet::mask_t kValidMask =
    (CapSet::mask_t{1} << (CAP_LAST_CAP + 1)) - CapSet::mask_t{1};

bool hasUnknownBits(CapSet set) {
    return (set.mask() & ~kValidMask) != 0u;
}

ParseResult fail(ParseError error) {
    ParseResult result;
    result.ok = false;
    result.error = error;
    return result;
}

}  // namespace

const char* parseErrorName(ParseError error) {
    switch (error) {
        case ParseError::None:
            return "ok";
        case ParseError::EmptyPayload:
            return "empty_payload";
        case ParseError::BadLength:
            return "bad_length";
        case ParseError::BadMagic:
            return "bad_magic";
        case ParseError::UnknownRevision:
            return "unknown_revision";
        case ParseError::UnsupportedV1:
            return "unsupported_v1";
        case ParseError::ReservedFlagsSet:
            return "reserved_flags_set";
        case ParseError::UnknownCapBits:
            return "unknown_cap_bits";
    }
    return "unknown_error";
}

ParseResult parseVfsCap(ByteView bytes, bool strict) {
    if (bytes.empty() || bytes.data() == nullptr) {
        return fail(ParseError::EmptyPayload);
    }

    const std::size_t size = bytes.size();
    if (size != XATTR_CAPS_SZ_1 && size != XATTR_CAPS_SZ_2 &&
        size != XATTR_CAPS_SZ_3) {
        return fail(ParseError::BadLength);
    }

    const std::uint8_t* p = bytes.data();
    const std::uint32_t magicEtc = readLe32(p);
    const std::uint32_t revision = magicEtc & VFS_CAP_REVISION_MASK;
    const std::uint32_t flags = magicEtc & ~VFS_CAP_REVISION_MASK;

    if ((flags & ~VFS_CAP_FLAGS_EFFECTIVE) != 0u) {
        return fail(ParseError::ReservedFlagsSet);
    }

    CapXattr cap;
    cap.fE = (flags & VFS_CAP_FLAGS_EFFECTIVE) != 0u;

    if (revision == VFS_CAP_REVISION_1) {
        if (size != XATTR_CAPS_SZ_1) {
            return fail(ParseError::BadLength);
        }
        // Revision 1 (single 32-bit word) predates the 64-bit policy surface.
        return fail(ParseError::UnsupportedV1);
    }

    if (revision == VFS_CAP_REVISION_2) {
        if (size != XATTR_CAPS_SZ_2) {
            return fail(ParseError::BadLength);
        }
        cap.revision = CapRevision::V2;
        const std::uint32_t pLow = readLe32(p + 4u);
        const std::uint32_t pHigh = readLe32(p + 8u);
        const std::uint32_t iLow = readLe32(p + 12u);
        const std::uint32_t iHigh = readLe32(p + 16u);
        cap.fP = capFromWords(pLow, pHigh);
        cap.fI = capFromWords(iLow, iHigh);
        cap.rootid = 0u;
    } else if (revision == VFS_CAP_REVISION_3) {
        if (size != XATTR_CAPS_SZ_3) {
            return fail(ParseError::BadLength);
        }
        cap.revision = CapRevision::V3;
        const std::uint32_t pLow = readLe32(p + 4u);
        const std::uint32_t pHigh = readLe32(p + 8u);
        const std::uint32_t iLow = readLe32(p + 12u);
        const std::uint32_t iHigh = readLe32(p + 16u);
        cap.fP = capFromWords(pLow, pHigh);
        cap.fI = capFromWords(iLow, iHigh);
        cap.rootid = readLe32(p + 20u);
    } else {
        return fail(ParseError::UnknownRevision);
    }

    if (strict && (hasUnknownBits(cap.fP) || hasUnknownBits(cap.fI))) {
        return fail(ParseError::UnknownCapBits);
    }

    ParseResult result;
    result.ok = true;
    result.error = ParseError::None;
    result.cap = cap;
    return result;
}

ParseResult parseVfsCap(const std::vector<std::uint8_t>& bytes, bool strict) {
    return parseVfsCap(ByteView(bytes.data(), bytes.size()), strict);
}

std::vector<std::uint8_t> encodeVfsCap(const CapXattr& cap) {
    if (hasUnknownBits(cap.fP) || hasUnknownBits(cap.fI)) {
        throw std::invalid_argument("capability bit out of supported range");
    }

    std::uint32_t revision = 0u;
    std::size_t total = 0u;
    switch (cap.revision) {
        case CapRevision::V2:
            revision = VFS_CAP_REVISION_2;
            total = XATTR_CAPS_SZ_2;
            break;
        case CapRevision::V3:
            revision = VFS_CAP_REVISION_3;
            total = XATTR_CAPS_SZ_3;
            break;
        case CapRevision::V1:
        case CapRevision::None:
        default:
            throw std::invalid_argument("unsupported capability revision");
    }

    std::vector<std::uint8_t> out(total, 0u);
    std::uint32_t magic = revision;
    if (cap.fE) {
        magic |= VFS_CAP_FLAGS_EFFECTIVE;
    }
    writeLe32(out, 0u, magic);
    writeLe32(out, 4u, capLowWord(cap.fP));
    writeLe32(out, 8u, capHighWord(cap.fP));
    writeLe32(out, 12u, capLowWord(cap.fI));
    writeLe32(out, 16u, capHighWord(cap.fI));
    if (cap.revision == CapRevision::V3) {
        writeLe32(out, 20u, cap.rootid);
    }
    return out;
}

CapXattr makeFileCapV2(CapSet fP, CapSet fI, bool fE) {
    CapXattr cap;
    cap.revision = CapRevision::V2;
    cap.fP = fP;
    cap.fI = fI;
    cap.fE = fE;
    cap.rootid = 0u;
    return cap;
}

CapXattr makeFileCapV3(CapSet fP, CapSet fI, bool fE, std::uint32_t rootid) {
    CapXattr cap;
    cap.revision = CapRevision::V3;
    cap.fP = fP;
    cap.fI = fI;
    cap.fE = fE;
    cap.rootid = rootid;
    return cap;
}

}  // namespace capaudit
