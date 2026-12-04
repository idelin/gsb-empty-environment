#include "cheri/concentrate.h"

namespace cheri {
namespace {

constexpr std::uint16_t kMantissaHalf = std::uint16_t{1} << (kMantissaBits - 2);

struct Corrections {
    std::uint8_t l_carry = 0;
    std::int8_t c_b = 0;
    std::int8_t c_t = 0;
};

struct ComposeResult {
    Address65 value{};
    bool malformed = false;
};

constexpr std::uint64_t low_mask(std::uint8_t bits) noexcept {
    return bits == 0 ? 0 : (std::uint64_t{1} << bits) - 1;
}

std::uint64_t shifted_mantissa(std::uint16_t mantissa,
                               std::uint8_t exponent,
                               bool& carry) noexcept {
    carry = false;
    if (mantissa == 0) {
        return 0;
    }
    const std::uint64_t value =
        static_cast<std::uint64_t>(mantissa) << exponent;
    carry = static_cast<std::uint64_t>(mantissa) >
            (UINT64_MAX >> exponent);
    return value;
}

ComposeResult compose_bound(std::uint64_t address, std::uint16_t mantissa,
                            std::uint8_t exponent,
                            std::int8_t correction) noexcept {
    ComposeResult result;
    const std::uint8_t high_shift =
        static_cast<std::uint8_t>(exponent + kMantissaBits);

    Address65 high_part{};
    if (high_shift < kMantissaBits) {
        result.malformed = true;
        return result;
    }

    if (high_shift < 64) {
        const std::uint64_t quotient = address >> high_shift;
        const std::uint64_t correction_limit =
            std::uint64_t{1} << (64 - high_shift);
        if (correction < 0 && quotient == 0) {
            result.malformed = true;
            return result;
        }
        const std::uint64_t corrected =
            correction < 0
                ? quotient - 1
                : quotient + static_cast<std::uint64_t>(correction);
        if (corrected > correction_limit) {
            result.malformed = true;
            return result;
        }
        if (corrected == correction_limit) {
            high_part = Address65::address_space_end();
        } else {
            high_part.value = corrected << high_shift;
        }
    } else if (high_shift == 64) {
        if (correction < 0) {
            result.malformed = true;
            return result;
        }
        if (correction > 0) {
            high_part = Address65::address_space_end();
        }
    } else {
        // The address space is smaller than one mantissa window.  There are
        // no representable high address bits to correct.
        if (correction != 0) {
            result.malformed = true;
            return result;
        }
    }

    bool carry = false;
    const std::uint64_t low =
        shifted_mantissa(mantissa, exponent, carry);

    if (carry && low != 0) {
        // More than 2^64: outside the architectural 65-bit bound range.
        result.malformed = true;
        return result;
    }

    if (high_part.carry) {
        if (low != 0) {
            result.malformed = true;
            return result;
        }
        result.value = Address65::address_space_end();
        return result;
    }

    if (carry) {
        if (high_part.value != 0) {
            result.malformed = true;
            return result;
        }
        result.value = Address65::address_space_end();
        return result;
    }

    result.value.value = high_part.value | low;
    result.value.carry = false;
    return result;
}

Corrections calculate_corrections(std::uint64_t address,
                                  std::uint16_t b,
                                  std::uint16_t t,
                                  std::uint8_t exponent,
                                  bool internal_exponent) noexcept {
    const std::uint16_t a_mid =
        static_cast<std::uint16_t>((address >> exponent) & kMantissaMask);
    // R = B - 2^(MW-2).  A, B and T in the upper region relative to R
    // receive a one-window correction.  This is the correction predicate
    // used by Concentrate to make the bounds straddle an address window.
    const std::uint16_t r =
        static_cast<std::uint16_t>((b - kMantissaHalf) & kMantissaMask);
    const bool a_below_r = a_mid < r;
    const bool b_below_r = b < r;
    const bool t_below_r = t < r;

    Corrections corrections;
    if (static_cast<std::uint8_t>(exponent + kMantissaBits) < 64) {
        if (a_below_r != b_below_r) {
            corrections.c_b = b_below_r ? 1 : -1;
        }
        if (a_below_r != t_below_r) {
            corrections.c_t = t_below_r ? 1 : -1;
        }
    }

    // The high two bits of T are reconstructed from B plus these carry
    // contributions.  The model keeps the full 14-bit logical T, but exposes
    // L_carry for consumers that need the architectural reconstruction
    // relation.
    if (internal_exponent) {
        corrections.l_carry = static_cast<std::uint8_t>(
            ((t >> 3) < (b >> 3)) ? 1 : 0);
    } else {
        corrections.l_carry = static_cast<std::uint8_t>(
            ((t & 0x0fff) < (b & 0x0fff)) ? 1 : 0);
    }
    return corrections;
}

RepresentableRange make_representable_range(Address65 base,
                                            std::uint8_t exponent) noexcept {
    RepresentableRange range;
    const std::uint8_t window_shift =
        static_cast<std::uint8_t>(exponent + kMantissaBits);

    if (window_shift >= 64) {
        // A window of 2^64 or larger covers the complete 64-bit address
        // space.  This is the legal infinite-bounds encoding.
        range.full = true;
        range.base = 0;
        range.length = 0;
        return range;
    }

    const std::uint64_t length = std::uint64_t{1} << window_shift;
    const std::uint64_t quarter =
        std::uint64_t{1} << (exponent + kMantissaBits - 2);
    range.base = base.value - quarter;
    range.length = length;
    range.wraps = length > (UINT64_MAX - range.base);
    return range;
}

Result failure(const Capability& original, ErrorCode error) noexcept {
    Result result;
    result.ok = false;
    result.error = error;
    result.capability = original;
    result.capability.tag = false;
    return result;
}

Result success(Capability capability) noexcept {
    Result result;
    result.ok = true;
    result.error = ErrorCode::None;
    result.capability = capability;
    return result;
}

bool key_is_usable(const Capability& key, std::uint16_t required_otype,
                   PermSet required_permission) noexcept {
    return key.tag && key.valid() && !key.sealed && key.otype != kOtypeNone &&
           key.otype == required_otype &&
           (key.permissions & required_permission) != 0;
}

bool has_data_permissions(PermSet permissions) noexcept {
    return (permissions & (perm::data::Read | perm::data::Write)) != 0;
}

Address65 add_length(std::uint64_t base, std::uint64_t length,
                     bool& overflow) noexcept {
    overflow = false;
    if (length == 0) {
        return Address65::from_u64(base);
    }
    if (length > UINT64_MAX - base) {
        if (base != 0 && length == UINT64_MAX - base + 1) {
            return Address65::address_space_end();
        }
        overflow = true;
        return Address65{};
    }
    const std::uint64_t sum = base + length;
    if (sum == 0 && length != 0) {
        return Address65::address_space_end();
    }
    return Address65::from_u64(sum);
}

}  // namespace

bool RepresentableRange::contains_top(Address65 top) const noexcept {
    if (full) {
        return true;
    }
    if (top.carry) {
        return false;
    }
    const std::uint64_t offset = top.value - base;
    return offset <= length;
}

bool DecodedBounds::valid_interval() const noexcept {
    return !malformed && base < top;
}

bool DecodedBounds::contains(std::uint64_t address) const noexcept {
    if (!valid_interval() || address < base.value) {
        return false;
    }
    if (top.carry) {
        return true;
    }
    return address < top.value;
}

bool Capability::valid() const noexcept {
    if (!tag || !bounds.fields_in_range()) {
        return false;
    }
    const DecodedBounds decoded_bounds = decoded();
    return decoded_bounds.valid_interval();
}

DecodedBounds Capability::decoded() const noexcept {
    return Concentrate::decode(address, bounds);
}

bool Capability::in_bounds(std::uint64_t value) const noexcept {
    return tag && decoded().contains(value);
}

bool Capability::in_representable(std::uint64_t value) const noexcept {
    return tag && bounds.fields_in_range() &&
           decoded().representable.contains(value);
}

std::string_view error_message(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::None:
            return "success";
        case ErrorCode::InvalidTag:
            return "capability tag is clear";
        case ErrorCode::SealedCapability:
            return "capability is sealed";
        case ErrorCode::PermissionDenied:
            return "permission denied";
        case ErrorCode::OutOfBounds:
            return "address is outside capability bounds";
        case ErrorCode::NotMonotonic:
            return "derivation is not monotonic";
        case ErrorCode::NotRepresentable:
            return "address is outside the representable window";
        case ErrorCode::UnrepresentableBounds:
            return "bounds cannot be encoded representably";
        case ErrorCode::NotExact:
            return "bounds are not exactly representable";
        case ErrorCode::TypeMismatch:
            return "sealing type does not match";
        case ErrorCode::NotSentry:
            return "capability is not an invokeable sentry";
        case ErrorCode::AddressOverflow:
            return "address arithmetic overflow";
        case ErrorCode::MalformedEncoding:
            return "malformed compressed bounds";
    }
    return "unknown error";
}

DecodedBounds Concentrate::decode(std::uint64_t address,
                                  const CompressedBounds& bounds) noexcept {
    DecodedBounds result;
    if (!bounds.fields_in_range()) {
        result.malformed = true;
        return result;
    }

    std::uint16_t b = bounds.b;
    std::uint16_t t = bounds.t;
    if (bounds.ie) {
        // Internal-exponent form: the low three mantissa bits are part of
        // the in-field exponent representation and do not contribute to
        // boundary precision.
        b = static_cast<std::uint16_t>(b & 0x3ff8);
        t = static_cast<std::uint16_t>(t & 0x3ff8);
    }

    result.b = b;
    result.t = t;
    result.exponent = bounds.e;
    result.internal_exponent = bounds.ie;

    const Corrections corrections =
        calculate_corrections(address, b, t, bounds.e, bounds.ie);
    result.l_carry = corrections.l_carry;
    result.c_b = corrections.c_b;
    result.c_t = corrections.c_t;

    const ComposeResult base =
        compose_bound(address, b, bounds.e, corrections.c_b);
    const ComposeResult top =
        compose_bound(address, t, bounds.e, corrections.c_t);
    result.base = base.value;
    result.top = top.value;

    if (base.malformed || top.malformed) {
        result.malformed = true;
        return result;
    }

    if (result.top > Address65::address_space_end()) {
        result.malformed = true;
        return result;
    }

    result.representable = make_representable_range(result.base, bounds.e);

    if (!(result.base < result.top) ||
        !result.representable.contains(result.base.value) ||
        !result.representable.contains_top(result.top) ||
        !result.representable.contains(address)) {
        result.malformed = true;
    }
    return result;
}

EncodeResult Concentrate::encode(std::uint64_t address, Address65 base,
                                 Address65 top, bool exact) noexcept {
    return encode_within(address, base, top, Address65::from_u64(0),
                         Address65::address_space_end(), exact);
}

EncodeResult Concentrate::encode_within(std::uint64_t address, Address65 base,
                                        Address65 top, Address65 parent_base,
                                        Address65 parent_top,
                                        bool exact) noexcept {
    EncodeResult result;
    result.error = ErrorCode::UnrepresentableBounds;
    if (base.carry || !base.is_valid_form() || !top.is_valid_form() ||
        !parent_base.is_valid_form() || !parent_top.is_valid_form()) {
        result.error = ErrorCode::MalformedEncoding;
        return result;
    }
    if (!(base < top) || base < parent_base || top > parent_top) {
        result.error = ErrorCode::NotMonotonic;
        return result;
    }

    for (std::uint8_t exponent = 0; exponent <= kMaxExponent; ++exponent) {
        const std::uint64_t base_units = base.value >> exponent;
        const std::uint16_t b =
            static_cast<std::uint16_t>(base_units & kMantissaMask);

        std::uint16_t t = 0;
        if (top.is_address_space_end()) {
            // 2^64 is representable exactly only in the largest two
            // mantissa windows.  The T field needs the carry bit of the
            // mantissa; lower exponents would need more than 14 bits.
            if (exponent < 51) {
                continue;
            }
            t = static_cast<std::uint16_t>(std::uint64_t{1} << (64 - exponent));
        } else {
            const std::uint64_t top_units = top.value >> exponent;
            const std::uint64_t remainder =
                top.value & low_mask(exponent);
            const std::uint64_t rounded_units =
                (!exact && remainder != 0) ? top_units + 1 : top_units;
            t = static_cast<std::uint16_t>(rounded_units & kMantissaMask);
        }

        CompressedBounds candidate{false, exponent, b, t};
        const DecodedBounds decoded = decode(address, candidate);
        if (decoded.malformed) {
            continue;
        }

        const bool endpoints_ok =
            exact ? (decoded.base == base && decoded.top == top)
                  : (decoded.base <= base && decoded.top >= top);
        if (!endpoints_ok) {
            continue;
        }
        if (!(decoded.base >= parent_base && decoded.top <= parent_top)) {
            continue;
        }
        if (!(decoded.base < decoded.top)) {
            continue;
        }
        if (!decoded.representable.contains(address)) {
            continue;
        }

        result.ok = true;
        result.bounds = candidate;
        result.decoded = decoded;
        result.error = ErrorCode::None;
        return result;
    }

    result.error = exact ? ErrorCode::NotExact
                         : ErrorCode::UnrepresentableBounds;
    return result;
}

Address65 Concentrate::round_down(Address65 value,
                                   std::uint8_t exponent) noexcept {
    if (value.carry || exponent > kMaxExponent) {
        return value;
    }
    const std::uint64_t mask = low_mask(exponent);
    return Address65::from_u64(value.value & ~mask);
}

Address65 Concentrate::round_up(Address65 value,
                                 std::uint8_t exponent) noexcept {
    if (value.carry || exponent > kMaxExponent) {
        return value;
    }
    const std::uint64_t mask = low_mask(exponent);
    const std::uint64_t remainder = value.value & mask;
    if (remainder == 0) {
        return value;
    }
    const std::uint64_t increment = mask + 1 - remainder;
    if (value.value > UINT64_MAX - increment) {
        return Address65::address_space_end();
    }
    return Address65::from_u64(value.value + increment);
}

Capability CapabilityArbiter::make_root(std::uint64_t address, Address65 base,
                                        Address65 top, PermSet permissions,
                                        std::uint16_t otype) noexcept {
    Capability capability;
    capability.address = address;
    capability.permissions = permissions;
    capability.otype = otype;

    const EncodeResult encoded =
        Concentrate::encode(address, base, top, true);
    if (!encoded.ok) {
        capability.tag = false;
        return capability;
    }
    if (!encoded.decoded.contains(address)) {
        capability.tag = false;
        return capability;
    }
    capability.bounds = encoded.bounds;
    capability.tag = true;
    return capability;
}

Result CapabilityArbiter::CSetBounds(const Capability& parent,
                                     Address65 new_base, Address65 new_top,
                                     bool exact) noexcept {
    if (!parent.tag || !parent.valid()) {
        return failure(parent, ErrorCode::InvalidTag);
    }
    if (parent.sealed) {
        return failure(parent, ErrorCode::SealedCapability);
    }
    if ((parent.permissions & perm::SetBounds) == 0) {
        return failure(parent, ErrorCode::PermissionDenied);
    }
    if (new_base.carry || !new_base.is_valid_form() ||
        !new_top.is_valid_form() || !(new_base < new_top)) {
        return failure(parent, ErrorCode::OutOfBounds);
    }

    const DecodedBounds parent_bounds = parent.decoded();
    if (!parent_bounds.valid_interval() ||
        !(new_base >= parent_bounds.base) ||
        !(new_top <= parent_bounds.top)) {
        return failure(parent, ErrorCode::NotMonotonic);
    }

    const EncodeResult encoded =
        Concentrate::encode_within(new_base.value, new_base, new_top,
                                   parent_bounds.base, parent_bounds.top,
                                   exact);
    if (!encoded.ok) {
        return failure(parent, encoded.error);
    }
    if (!(encoded.decoded.base >= parent_bounds.base) ||
        !(encoded.decoded.top <= parent_bounds.top)) {
        return failure(parent, ErrorCode::NotMonotonic);
    }

    // CSetBounds/Exact produce a pointer at the (possibly rounded) new
    // lower bound, so the derived address is always in-bounds.
    Capability child = parent;
    child.address = encoded.decoded.base.value;
    child.bounds = encoded.bounds;
    child.sealed = false;
    child.otype = kOtypeNone;
    child.tag = true;
    return success(child);
}

Result CapabilityArbiter::CSetBounds(const Capability& parent,
                                     std::uint64_t new_base,
                                     std::uint64_t new_length,
                                     bool exact) noexcept {
    bool overflow = false;
    const Address65 top = add_length(new_base, new_length, overflow);
    if (overflow) {
        return failure(parent, ErrorCode::AddressOverflow);
    }
    return CSetBounds(parent, Address65::from_u64(new_base), top, exact);
}

Result CapabilityArbiter::CSetBoundsExact(const Capability& parent,
                                          Address65 new_base,
                                          Address65 new_top) noexcept {
    return CSetBounds(parent, new_base, new_top, true);
}

Result CapabilityArbiter::CSetBoundsExact(const Capability& parent,
                                          std::uint64_t new_base,
                                          std::uint64_t new_length) noexcept {
    return CSetBounds(parent, new_base, new_length, true);
}

Result CapabilityArbiter::CAndPerm(const Capability& source,
                                   PermSet mask) noexcept {
    if (!source.tag || !source.valid()) {
        return failure(source, ErrorCode::InvalidTag);
    }
    if (source.sealed) {
        return failure(source, ErrorCode::SealedCapability);
    }
    if ((mask & static_cast<PermSet>(~source.permissions)) != 0) {
        return failure(source, ErrorCode::PermissionDenied);
    }

    Capability child = source;
    child.permissions = static_cast<PermSet>(source.permissions & mask);
    child.tag = true;
    return success(child);
}

Result CapabilityArbiter::CSeal(const Capability& source,
                                const Capability& key) noexcept {
    if (!source.tag || !source.valid()) {
        return failure(source, ErrorCode::InvalidTag);
    }
    if (source.sealed || source.otype != kOtypeNone) {
        return failure(source, ErrorCode::TypeMismatch);
    }
    if ((source.permissions & perm::Seal) == 0) {
        return failure(source, ErrorCode::PermissionDenied);
    }
    if (!key.tag || !key.valid() || key.sealed ||
        key.otype == kOtypeNone) {
        return failure(source, ErrorCode::TypeMismatch);
    }
    if ((key.permissions & perm::Seal) == 0) {
        return failure(source, ErrorCode::PermissionDenied);
    }

    Capability sealed = source;
    sealed.sealed = true;
    sealed.otype = key.otype;
    sealed.tag = true;
    return success(sealed);
}

Result CapabilityArbiter::CSeal(const Capability& source,
                                std::uint16_t otype) noexcept {
    if (!source.tag || !source.valid()) {
        return failure(source, ErrorCode::InvalidTag);
    }
    if (source.sealed || source.otype != kOtypeNone) {
        return failure(source, ErrorCode::TypeMismatch);
    }
    if ((source.permissions & perm::Seal) == 0) {
        return failure(source, ErrorCode::PermissionDenied);
    }
    if (otype == kOtypeNone) {
        return failure(source, ErrorCode::TypeMismatch);
    }

    Capability sealed = source;
    sealed.sealed = true;
    sealed.otype = otype;
    sealed.tag = true;
    return success(sealed);
}

Result CapabilityArbiter::CUnseal(const Capability& sealed,
                                  const Capability& key) noexcept {
    if (!sealed.tag || !sealed.valid()) {
        return failure(sealed, ErrorCode::InvalidTag);
    }
    if (!sealed.sealed || sealed.otype == kOtypeNone) {
        return failure(sealed, ErrorCode::TypeMismatch);
    }
    if (!key.tag || !key.valid() || key.sealed) {
        return failure(sealed, ErrorCode::TypeMismatch);
    }
    if (key.otype != sealed.otype || key.otype == kOtypeNone) {
        return failure(sealed, ErrorCode::TypeMismatch);
    }
    if ((key.permissions & perm::Unseal) == 0) {
        return failure(sealed, ErrorCode::PermissionDenied);
    }

    Capability unsealed = sealed;
    unsealed.sealed = false;
    unsealed.otype = kOtypeNone;
    unsealed.tag = true;
    return success(unsealed);
}

Result CapabilityArbiter::CSealSentry(const Capability& source,
                                      const Capability& key) noexcept {
    if (!source.tag || !source.valid()) {
        return failure(source, ErrorCode::InvalidTag);
    }
    if (source.sealed || source.otype != kOtypeNone) {
        return failure(source, ErrorCode::TypeMismatch);
    }
    if (!key_is_usable(key, kOtypeSentry, perm::Seal)) {
        return failure(source, ErrorCode::TypeMismatch);
    }
    if ((source.permissions & (perm::Execute | perm::Invoke)) !=
        (perm::Execute | perm::Invoke)) {
        return failure(source, ErrorCode::PermissionDenied);
    }
    if (has_data_permissions(source.permissions)) {
        return failure(source, ErrorCode::NotSentry);
    }
    if (!source.in_bounds(source.address)) {
        return failure(source, ErrorCode::OutOfBounds);
    }

    Capability sentry = source;
    sentry.sealed = true;
    sentry.otype = kOtypeSentry;
    // Only control-transfer authority survives sentry sealing.
    sentry.permissions = perm::Execute | perm::Invoke;
    sentry.tag = true;
    return success(sentry);
}

InvokeResult CapabilityArbiter::CInvoke(const Capability& sentry) noexcept {
    InvokeResult result;
    result.error = ErrorCode::NotSentry;
    if (!sentry.tag || !sentry.valid()) {
        result.error = ErrorCode::InvalidTag;
        return result;
    }
    if (!sentry.sealed || sentry.otype != kOtypeSentry) {
        return result;
    }
    if ((sentry.permissions & (perm::Execute | perm::Invoke)) !=
        (perm::Execute | perm::Invoke)) {
        result.error = ErrorCode::PermissionDenied;
        return result;
    }
    if (has_data_permissions(sentry.permissions)) {
        return result;
    }
    if (!sentry.in_bounds(sentry.address)) {
        result.error = ErrorCode::OutOfBounds;
        return result;
    }

    result.ok = true;
    result.entry = sentry.address;
    result.error = ErrorCode::None;
    return result;
}

Result CapabilityArbiter::CSetAddress(const Capability& source,
                                      std::uint64_t new_address) noexcept {
    if (!source.tag || !source.valid()) {
        return failure(source, ErrorCode::InvalidTag);
    }
    if (source.sealed) {
        return failure(source, ErrorCode::SealedCapability);
    }
    const DecodedBounds decoded = source.decoded();
    if (!decoded.representable.contains(new_address)) {
        return failure(source, ErrorCode::NotRepresentable);
    }

    Capability derived = source;
    derived.address = new_address;
    derived.tag = true;
    return success(derived);
}

Result CapabilityArbiter::CAddOffset(const Capability& source,
                                     std::int64_t delta) noexcept {
    if (!source.tag || !source.valid()) {
        return failure(source, ErrorCode::InvalidTag);
    }
    if (source.sealed) {
        return failure(source, ErrorCode::SealedCapability);
    }

    std::uint64_t new_address = source.address;
    if (delta >= 0) {
        const std::uint64_t increment = static_cast<std::uint64_t>(delta);
        if (source.address > UINT64_MAX - increment) {
            return failure(source, ErrorCode::AddressOverflow);
        }
        new_address += increment;
    } else {
        // Avoid taking INT64_MIN directly.
        const std::uint64_t decrement =
            static_cast<std::uint64_t>(-(delta + 1)) + 1;
        if (source.address < decrement) {
            return failure(source, ErrorCode::AddressOverflow);
        }
        new_address -= decrement;
    }
    return CSetAddress(source, new_address);
}

bool CapabilityArbiter::can_access(const Capability& capability,
                                   AccessKind kind, std::uint64_t address,
                                   std::size_t size) noexcept {
    if (!capability.tag || !capability.valid() || capability.sealed) {
        return false;
    }

    switch (kind) {
        case AccessKind::Read:
            if ((capability.permissions & perm::Read) == 0) {
                return false;
            }
            break;
        case AccessKind::Write:
            if ((capability.permissions & perm::Write) == 0) {
                return false;
            }
            break;
        case AccessKind::Execute:
            if ((capability.permissions & perm::Execute) == 0) {
                return false;
            }
            break;
    }

    const DecodedBounds decoded = capability.decoded();
    if (!decoded.valid_interval() || address < decoded.base.value) {
        return false;
    }

    if (size == 0) {
        if (decoded.top.carry) {
            return true;
        }
        return address <= decoded.top.value;
    }

    if (size - 1 > UINT64_MAX - address) {
        return false;
    }
    const std::uint64_t last = address + static_cast<std::uint64_t>(size - 1);
    if (decoded.top.carry) {
        return true;
    }
    return last < decoded.top.value;
}

Result CSetBounds(const Capability& parent, Address65 new_base,
                  Address65 new_top, bool exact) noexcept {
    return CapabilityArbiter::CSetBounds(parent, new_base, new_top, exact);
}

Result CSetBounds(const Capability& parent, std::uint64_t new_base,
                  std::uint64_t new_length, bool exact) noexcept {
    return CapabilityArbiter::CSetBounds(parent, new_base, new_length, exact);
}

Result CSetBoundsExact(const Capability& parent, Address65 new_base,
                       Address65 new_top) noexcept {
    return CapabilityArbiter::CSetBoundsExact(parent, new_base, new_top);
}

Result CSetBoundsExact(const Capability& parent, std::uint64_t new_base,
                       std::uint64_t new_length) noexcept {
    return CapabilityArbiter::CSetBoundsExact(parent, new_base, new_length);
}

Result CAndPerm(const Capability& source, PermSet mask) noexcept {
    return CapabilityArbiter::CAndPerm(source, mask);
}

Result CSeal(const Capability& source, const Capability& key) noexcept {
    return CapabilityArbiter::CSeal(source, key);
}

Result CSeal(const Capability& source, std::uint16_t otype) noexcept {
    return CapabilityArbiter::CSeal(source, otype);
}

Result CUnseal(const Capability& sealed, const Capability& key) noexcept {
    return CapabilityArbiter::CUnseal(sealed, key);
}

Result CSealSentry(const Capability& source, const Capability& key) noexcept {
    return CapabilityArbiter::CSealSentry(source, key);
}

InvokeResult CInvoke(const Capability& sentry) noexcept {
    return CapabilityArbiter::CInvoke(sentry);
}

Result CSetAddress(const Capability& source,
                   std::uint64_t new_address) noexcept {
    return CapabilityArbiter::CSetAddress(source, new_address);
}

Result CAddOffset(const Capability& source, std::int64_t delta) noexcept {
    return CapabilityArbiter::CAddOffset(source, delta);
}

Result cset_bounds(const Capability& parent, Address65 new_base,
                  Address65 new_top, bool exact) noexcept {
    return CapabilityArbiter::CSetBounds(parent, new_base, new_top, exact);
}

Result cset_bounds_exact(const Capability& parent, Address65 new_base,
                         Address65 new_top) noexcept {
    return CapabilityArbiter::CSetBoundsExact(parent, new_base, new_top);
}

Result cand_perm(const Capability& source, PermSet mask) noexcept {
    return CapabilityArbiter::CAndPerm(source, mask);
}

Result cseal(const Capability& source, const Capability& key) noexcept {
    return CapabilityArbiter::CSeal(source, key);
}

Result cunseal(const Capability& sealed, const Capability& key) noexcept {
    return CapabilityArbiter::CUnseal(sealed, key);
}

InvokeResult cinvoke(const Capability& sentry) noexcept {
    return CapabilityArbiter::CInvoke(sentry);
}

}  // namespace cheri
