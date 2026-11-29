#ifndef CAPAUDIT_VFS_CAPS_HPP
#define CAPAUDIT_VFS_CAPS_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "capaudit/capabilities.hpp"

namespace capaudit {

// Kernel VFS_CAP_* constants (linux/capability.h, fs/xattr.c).
constexpr std::uint32_t VFS_CAP_REVISION_MASK = 0xFF000000u;
constexpr std::uint32_t VFS_CAP_REVISION_SHIFT = 24u;
constexpr std::uint32_t VFS_CAP_FLAGS_EFFECTIVE = 0x000001u;

constexpr std::uint32_t VFS_CAP_REVISION_1 = 0x01000000u;
constexpr std::uint32_t XATTR_CAPS_SZ_1 = 12u;
constexpr std::uint32_t VFS_CAP_REVISION_2 = 0x02000000u;
constexpr std::uint32_t XATTR_CAPS_SZ_2 = 20u;
constexpr std::uint32_t VFS_CAP_REVISION_3 = 0x03000000u;
constexpr std::uint32_t XATTR_CAPS_SZ_3 = 24u;

constexpr std::size_t VFS_CAP_WORDS = 2u;

#if defined(__GNUC__) || defined(__clang__)
#define CAPAUDIT_PACKED __attribute__((packed))
#else
#define CAPAUDIT_PACKED
#endif

// On-disk little-endian layouts, kept for exact layout/size documentation.
// Parsing and encoding use explicit byte access (see readLe32/writeLe32) so the
// library does not depend on host endianness or struct padding behaviour.
struct CAPAUDIT_PACKED RawVfsCap1 {
    std::uint32_t magic_etc;
    std::uint32_t permitted;
    std::uint32_t inheritable;
};

struct CAPAUDIT_PACKED RawVfsCap3 {
    std::uint32_t magic_etc;
    std::uint32_t permitted[2];
    std::uint32_t inheritable[2];
    std::uint32_t rootid;  // revision 3 only
};

static_assert(sizeof(RawVfsCap1) == XATTR_CAPS_SZ_1, "vfs cap v1 must be 12 bytes");
static_assert(sizeof(RawVfsCap3) == XATTR_CAPS_SZ_3, "vfs cap v3 must be 24 bytes");

#undef CAPAUDIT_PACKED

// Non-owning view over a security.capability payload.
class ByteView {
public:
    ByteView() = default;
    ByteView(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0u; }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0u;
};

enum class CapRevision : std::uint8_t {
    None = 0,
    V1 = 1,
    V2 = 2,
    V3 = 3,
};

// Decoded representation of a security.capability xattr.
struct CapXattr {
    CapRevision revision = CapRevision::None;
    CapSet fI;          // file inheritable
    CapSet fP;          // file permitted
    bool fE = false;    // file effective bit (legacy "all effective" flag)
    std::uint32_t rootid = 0u;  // revision 3; implicit 0 for v1/v2
};

enum class ParseError {
    None = 0,
    EmptyPayload,
    BadLength,
    BadMagic,
    UnknownRevision,
    UnsupportedV1,
    ReservedFlagsSet,
    UnknownCapBits,
};

struct ParseResult {
    bool ok = false;
    ParseError error = ParseError::None;
    CapXattr cap;

    explicit operator bool() const noexcept { return ok; }
};

const char* parseErrorName(ParseError error);

// Parse a raw security.capability payload.
// When strict is true, capability bits beyond CAP_LAST_CAP (index 40) are rejected,
// matching a policy surface that only understands the documented capability range.
ParseResult parseVfsCap(ByteView bytes, bool strict = true);
ParseResult parseVfsCap(const std::vector<std::uint8_t>& bytes, bool strict = true);

// Serialise a decoded xattr back to its canonical little-endian on-disk form.
// Throws std::invalid_argument for an unsupported revision or out-of-range caps.
std::vector<std::uint8_t> encodeVfsCap(const CapXattr& cap);

// Convenience builders for tests and policy tooling.
CapXattr makeFileCapV2(CapSet fP, CapSet fI, bool fE);
CapXattr makeFileCapV3(CapSet fP, CapSet fI, bool fE, std::uint32_t rootid);

// Little-endian helpers (public for reuse by encoders/tests).
inline std::uint32_t readLe32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

inline void writeLe32(std::vector<std::uint8_t>& out, std::size_t offset,
                      std::uint32_t value) {
    out[offset] = static_cast<std::uint8_t>(value & 0xFFu);
    out[offset + 1u] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    out[offset + 2u] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    out[offset + 3u] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

inline CapSet capFromWords(std::uint32_t low, std::uint32_t high) {
    return CapSet(static_cast<CapSet::mask_t>(low) |
                  (static_cast<CapSet::mask_t>(high) << 32));
}

inline std::uint32_t capLowWord(CapSet set) noexcept {
    return static_cast<std::uint32_t>(set.mask() & 0xFFFFFFFFu);
}

inline std::uint32_t capHighWord(CapSet set) noexcept {
    return static_cast<std::uint32_t>(set.mask() >> 32);
}

}  // namespace capaudit

#endif  // CAPAUDIT_VFS_CAPS_HPP
