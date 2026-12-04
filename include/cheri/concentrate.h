#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace cheri {

// CHERI Concentrate 128 profile used by this embeddable model.
inline constexpr std::uint8_t kMantissaBits = 14;
inline constexpr std::uint8_t kExponentBits = 6;
inline constexpr std::uint8_t kMaxExponent = 52;
inline constexpr std::uint16_t kMantissaMask =
    static_cast<std::uint16_t>((std::uint16_t{1} << kMantissaBits) - 1);

// A 65-bit address value.  The additional bit is required because the
// exclusive top bound of a capability may legally be 2^64.
struct Address65 {
    std::uint64_t value = 0;
    bool carry = false;

    static constexpr Address65 from_u64(std::uint64_t v) noexcept {
        return Address65{v, false};
    }

    static constexpr Address65 address_space_end() noexcept {
        return Address65{0, true};
    }

    constexpr bool is_address_space_end() const noexcept {
        return carry && value == 0;
    }

    constexpr bool is_valid_form() const noexcept {
        return !carry || value == 0;
    }

    friend constexpr bool operator==(Address65 lhs, Address65 rhs) noexcept {
        return lhs.carry == rhs.carry && lhs.value == rhs.value;
    }

    friend constexpr bool operator!=(Address65 lhs, Address65 rhs) noexcept {
        return !(lhs == rhs);
    }

    friend constexpr bool operator<(Address65 lhs, Address65 rhs) noexcept {
        if (lhs.carry != rhs.carry) {
            return !lhs.carry;
        }
        return lhs.value < rhs.value;
    }

    friend constexpr bool operator<=(Address65 lhs, Address65 rhs) noexcept {
        return !(rhs < lhs);
    }

    friend constexpr bool operator>(Address65 lhs, Address65 rhs) noexcept {
        return rhs < lhs;
    }

    friend constexpr bool operator>=(Address65 lhs, Address65 rhs) noexcept {
        return !(lhs < rhs);
    }
};

// Permission bitmap.  Only a subset of the architectural CHERI permission
// names is needed by this arbitration model, but the bitmap is deliberately
// 16 bits wide so that an embedding simulator can reserve additional bits.
using PermSet = std::uint16_t;
namespace perm {
inline constexpr PermSet None = 0;
inline constexpr PermSet Read = 1u << 0;
inline constexpr PermSet Write = 1u << 1;
inline constexpr PermSet Execute = 1u << 2;
inline constexpr PermSet Load = 1u << 3;
inline constexpr PermSet Store = 1u << 4;
inline constexpr PermSet Seal = 1u << 5;
inline constexpr PermSet Unseal = 1u << 6;
inline constexpr PermSet SetBounds = 1u << 7;
inline constexpr PermSet Invoke = 1u << 8;
inline constexpr PermSet Global = 1u << 9;
inline constexpr PermSet AccessSystemRegs = 1u << 10;
inline constexpr PermSet CCall = 1u << 11;
inline constexpr PermSet All = 0x0fff;
namespace data {
inline constexpr PermSet Read = perm::Read | perm::Load;
inline constexpr PermSet Write = perm::Write | perm::Store;
}  // namespace data
}  // namespace perm

// Compressed boundary fields.  IE is the internal-exponent format flag.
// E is the effective alignment exponent (0..52), and B/T are 14-bit
// mantissas.  In the IE=1 format the low three mantissa bits are reserved by
// the exponent encoding and decode as zero, as in Concentrate's reduced
// precision internal-exponent form.
struct CompressedBounds {
    bool ie = false;
    std::uint8_t e = 0;
    std::uint16_t b = 0;
    std::uint16_t t = 0;

    constexpr bool fields_in_range() const noexcept {
        return e <= kMaxExponent && b <= kMantissaMask && t <= kMantissaMask;
    }
};

// Circular representable window.  CHERI's address space is circular and the
// Concentrate representable window may straddle 0, so the window is described
// by a start and a length rather than by an ordered pair of endpoints.
struct RepresentableRange {
    std::uint64_t base = 0;
    std::uint64_t length = 0;
    bool full = false;
    bool wraps = false;

    constexpr bool contains(std::uint64_t address) const noexcept {
        if (full) {
            return true;
        }
        const std::uint64_t offset = address - base;
        return offset < length;
    }

    // Half-open containment for an exclusive top bound.
    bool contains_top(Address65 top) const noexcept;

    constexpr std::uint64_t exclusive_top() const noexcept {
        if (full) {
            return 0;
        }
        return base + length;
    }
};

struct DecodedBounds {
    Address65 base{};
    Address65 top{};
    RepresentableRange representable{};
    std::uint8_t exponent = 0;
    bool internal_exponent = false;
    std::uint16_t b = 0;
    std::uint16_t t = 0;
    std::uint8_t l_carry = 0;
    std::int8_t c_b = 0;
    std::int8_t c_t = 0;
    bool malformed = false;

    bool valid_interval() const noexcept;
    bool contains(std::uint64_t address) const noexcept;
};

// A pointer with a validity tag.  Clearing the tag is the only way in which
// this model represents a failed capability arbitration operation.
struct Capability {
    bool tag = false;
    std::uint64_t address = 0;
    PermSet permissions = perm::None;
    std::uint16_t otype = 0;
    bool sealed = false;
    CompressedBounds bounds{};

    bool valid() const noexcept;
    DecodedBounds decoded() const noexcept;
    bool in_bounds(std::uint64_t address) const noexcept;
    bool in_representable(std::uint64_t address) const noexcept;
};

enum class ErrorCode {
    None = 0,
    InvalidTag,
    SealedCapability,
    PermissionDenied,
    OutOfBounds,
    NotMonotonic,
    NotRepresentable,
    UnrepresentableBounds,
    NotExact,
    TypeMismatch,
    NotSentry,
    AddressOverflow,
    MalformedEncoding,
};

std::string_view error_message(ErrorCode code) noexcept;

struct Result {
    bool ok = false;
    Capability capability{};
    ErrorCode error = ErrorCode::None;

    explicit constexpr operator bool() const noexcept { return ok; }
};

struct EncodeResult {
    bool ok = false;
    CompressedBounds bounds{};
    DecodedBounds decoded{};
    ErrorCode error = ErrorCode::None;

    explicit constexpr operator bool() const noexcept { return ok; }
};

struct InvokeResult {
    bool ok = false;
    std::uint64_t entry = 0;
    ErrorCode error = ErrorCode::None;

    explicit constexpr operator bool() const noexcept { return ok; }
};

enum class AccessKind { Read, Write, Execute };

// Concentrate codec.  It is stateless and uses only the C++17 standard
// library.  Encode() searches all legal exponents and returns the first (and
// therefore most precise) representation satisfying the requested monotone
// relation.
class Concentrate {
public:
    static DecodedBounds decode(std::uint64_t address,
                               const CompressedBounds& bounds) noexcept;

    // Exact requires both endpoints to decode exactly.  Otherwise the
    // selected bounds are a representable superset of [base, top).
    static EncodeResult encode(std::uint64_t address, Address65 base,
                               Address65 top, bool exact = false) noexcept;

    static EncodeResult encode_within(std::uint64_t address, Address65 base,
                                      Address65 top, Address65 parent_base,
                                      Address65 parent_top,
                                      bool exact = false) noexcept;

    static Address65 round_down(Address65 value, std::uint8_t exponent) noexcept;
    static Address65 round_up(Address65 value, std::uint8_t exponent) noexcept;
};

// Otype values used by the sentry/domain tests and by callers that want a
// concrete checked type domain.  Zero means "not a sealing type".
inline constexpr std::uint16_t kOtypeNone = 0;
inline constexpr std::uint16_t kOtypeSentry = 0x5357;
inline constexpr std::uint16_t kOtypeData = 0x4441;
inline constexpr std::uint16_t kOtypeSecret = 0x5345;

class CapabilityArbiter {
public:
    // Creates a root capability.  The requested address must lie in
    // [base, top); otherwise the returned tag is clear.
    static Capability make_root(std::uint64_t address, Address65 base,
                                Address65 top,
                                PermSet permissions = perm::All,
                                std::uint16_t otype = kOtypeNone) noexcept;

    static Result CSetBounds(const Capability& parent, Address65 new_base,
                             Address65 new_top, bool exact = false) noexcept;
    static Result CSetBounds(const Capability& parent, std::uint64_t new_base,
                             std::uint64_t new_length,
                             bool exact = false) noexcept;
    static Result CSetBoundsExact(const Capability& parent,
                                  Address65 new_base,
                                  Address65 new_top) noexcept;
    static Result CSetBoundsExact(const Capability& parent,
                                  std::uint64_t new_base,
                                  std::uint64_t new_length) noexcept;

    static Result CAndPerm(const Capability& source, PermSet mask) noexcept;

    // Bidirectional exact-domain sealing.  The key must be an unsealed
    // capability carrying Seal and a non-zero otype.
    static Result CSeal(const Capability& source,
                        const Capability& key) noexcept;
    static Result CSeal(const Capability& source,
                        std::uint16_t otype) noexcept;
    static Result CUnseal(const Capability& sealed,
                          const Capability& key) noexcept;

    // A sentry may only be created from an execute-only source and a key in
    // exactly the sentry type domain.
    static Result CSealSentry(const Capability& source,
                              const Capability& key) noexcept;
    static InvokeResult CInvoke(const Capability& sentry) noexcept;

    // Address derivation preserves the tag while the new address remains in
    // the representable window, even when it is outside the object bounds.
    static Result CSetAddress(const Capability& source,
                              std::uint64_t new_address) noexcept;
    static Result CAddOffset(const Capability& source,
                             std::int64_t delta) noexcept;

    static bool can_access(const Capability& capability, AccessKind kind,
                           std::uint64_t address, std::size_t size) noexcept;
};

// Architectural operation names exported at namespace scope.
Result CSetBounds(const Capability& parent, Address65 new_base,
                  Address65 new_top, bool exact = false) noexcept;
Result CSetBounds(const Capability& parent, std::uint64_t new_base,
                  std::uint64_t new_length, bool exact = false) noexcept;
Result CSetBoundsExact(const Capability& parent, Address65 new_base,
                       Address65 new_top) noexcept;
Result CSetBoundsExact(const Capability& parent, std::uint64_t new_base,
                       std::uint64_t new_length) noexcept;
Result CAndPerm(const Capability& source, PermSet mask) noexcept;
Result CSeal(const Capability& source, const Capability& key) noexcept;
Result CSeal(const Capability& source, std::uint16_t otype) noexcept;
Result CUnseal(const Capability& sealed, const Capability& key) noexcept;
Result CSealSentry(const Capability& source, const Capability& key) noexcept;
InvokeResult CInvoke(const Capability& sentry) noexcept;
Result CSetAddress(const Capability& source, std::uint64_t new_address) noexcept;
Result CAddOffset(const Capability& source, std::int64_t delta) noexcept;

// Lower-case aliases are useful when the library is embedded in a simulator
// whose instruction decoder already uses the architectural capitalised names.
Result cset_bounds(const Capability& parent, Address65 new_base,
                   Address65 new_top, bool exact = false) noexcept;
Result cset_bounds_exact(const Capability& parent, Address65 new_base,
                         Address65 new_top) noexcept;
Result cand_perm(const Capability& source, PermSet mask) noexcept;
Result cseal(const Capability& source, const Capability& key) noexcept;
Result cunseal(const Capability& sealed, const Capability& key) noexcept;
InvokeResult cinvoke(const Capability& sentry) noexcept;

}  // namespace cheri
