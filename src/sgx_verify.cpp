#include "sgx_verify/sgx_verify.h"

#include "aes_cmac.h"
#include "sha256.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace sgxverify {
namespace {

constexpr std::size_t kOffsetHeader = 0U;
constexpr std::size_t kOffsetVendor = 16U;
constexpr std::size_t kOffsetDate = 20U;
constexpr std::size_t kOffsetHeader2 = 24U;
constexpr std::size_t kOffsetReserved1 = 44U;
constexpr std::size_t kOffsetModulus = 128U;
constexpr std::size_t kOffsetExponent = 512U;
constexpr std::size_t kOffsetBody = 900U;
constexpr std::size_t kOffsetMiscselect = 900U;
constexpr std::size_t kOffsetMiscmask = 904U;
constexpr std::size_t kOffsetBodyReserved1 = 908U;
constexpr std::size_t kOffsetAttributes = 928U;
constexpr std::size_t kOffsetXfrm = 936U;
constexpr std::size_t kOffsetAttributemask = 944U;
constexpr std::size_t kOffsetAttributemaskXfrm = 952U;
constexpr std::size_t kOffsetEnclaveHash = 960U;
constexpr std::size_t kOffsetBodyReserved2 = 992U;
constexpr std::size_t kOffsetIsvProdId = 1024U;
constexpr std::size_t kOffsetIsvSvn = 1026U;
constexpr std::size_t kOffsetReserved4 = 1028U;

constexpr std::size_t kOffsetTokenValid = 0U;
constexpr std::size_t kOffsetTokenReserved1 = 4U;
constexpr std::size_t kOffsetTokenAttributes = 48U;
constexpr std::size_t kOffsetTokenXfrm = 56U;
constexpr std::size_t kOffsetTokenMrenclave = 64U;
constexpr std::size_t kOffsetTokenReserved2 = 96U;
constexpr std::size_t kOffsetTokenMrsigner = 128U;
constexpr std::size_t kOffsetTokenReserved3 = 160U;
constexpr std::size_t kOffsetTokenCpusvn = 192U;
constexpr std::size_t kOffsetTokenIsvProdId = 208U;
constexpr std::size_t kOffsetTokenIsvSvn = 210U;
constexpr std::size_t kOffsetTokenReserved4 = 212U;
constexpr std::size_t kOffsetTokenMac = 288U;

constexpr std::size_t kHeaderSize = 16U;
constexpr std::size_t kModulusSize = 384U;
constexpr std::size_t kReserved1Size = 84U;
constexpr std::size_t kBodyReserved1Size = 20U;
constexpr std::size_t kBodyReserved2Size = 32U;
constexpr std::size_t kReserved4Size = 12U;
constexpr std::size_t kTokenReserved1Size = 44U;
constexpr std::size_t kTokenReserved2Size = 32U;
constexpr std::size_t kTokenReserved3Size = 32U;
constexpr std::size_t kTokenReserved4Size = 24U;
constexpr std::size_t kCmacInputSize = 288U;

constexpr std::array<std::uint8_t, kHeaderSize> kSigstructHeader = {
    0x06U, 0x00U, 0x00U, 0x00U, 0xe1U, 0x00U, 0x00U, 0x00U,
    0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U};

constexpr std::array<std::uint8_t, 16U> kSigstructHeader2 = {
    0x01U, 0x01U, 0x00U, 0x00U, 0x60U, 0x00U, 0x00U, 0x00U,
    0x60U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U};

constexpr std::uint32_t kVendorOpenSource = 0x00000000U;
constexpr std::uint32_t kVendorIntel = 0x00008086U;

constexpr std::uint64_t kFlagInit = std::uint64_t{1U} << 0U;
constexpr std::uint64_t kFlagDebug = std::uint64_t{1U} << 1U;
constexpr std::uint64_t kFlagMode64Bit = std::uint64_t{1U} << 2U;
constexpr std::uint64_t kFlagProvisionKey = std::uint64_t{1U} << 4U;
constexpr std::uint64_t kFlagEinittokenKey = std::uint64_t{1U} << 5U;
constexpr std::uint64_t kFlagKss = std::uint64_t{1U} << 7U;
constexpr std::uint64_t kKnownFlags =
    kFlagInit | kFlagDebug | kFlagMode64Bit | kFlagProvisionKey |
    kFlagEinittokenKey | kFlagKss;

constexpr std::uint64_t kXfrmX87 = std::uint64_t{1U} << 0U;
constexpr std::uint64_t kXfrmSse = std::uint64_t{1U} << 1U;
constexpr std::uint64_t kXfrmAvx = std::uint64_t{1U} << 2U;
constexpr std::uint64_t kXfrmOpmask = std::uint64_t{1U} << 5U;
constexpr std::uint64_t kXfrmZmmHi256 = std::uint64_t{1U} << 6U;
constexpr std::uint64_t kXfrmHi16Zmm = std::uint64_t{1U} << 7U;
constexpr std::uint64_t kXfrmPkru = std::uint64_t{1U} << 9U;
constexpr std::uint64_t kAllowedXfrm =
    kXfrmX87 | kXfrmSse | kXfrmAvx | kXfrmOpmask | kXfrmZmmHi256 |
    kXfrmHi16Zmm | kXfrmPkru;
constexpr std::uint64_t kAvx512DependencyMask =
    kXfrmOpmask | kXfrmZmmHi256 | kXfrmHi16Zmm;
constexpr std::uint64_t kXfrmBaseline = kXfrmX87 | kXfrmSse;

constexpr std::uint32_t kMiscselectExinfo = 0x00000001U;
constexpr std::uint32_t kKnownMiscselect = kMiscselectExinfo;

constexpr std::uint64_t kRequiredAttributemaskFlags =
    kFlagDebug | kFlagMode64Bit | kFlagProvisionKey | kFlagEinittokenKey;

Result success() noexcept {
    return Result{ErrorCode::Ok, kNoOffset, "ok"};
}

Result failure(ErrorCode code, std::size_t offset,
               const char* message) noexcept {
    return Result{code, offset, message};
}

std::uint16_t read_u16_le(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0U]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1U]) << 8U));
}

std::uint32_t read_u32_le(const std::uint8_t* data) noexcept {
    return static_cast<std::uint32_t>(data[0U]) |
           (static_cast<std::uint32_t>(data[1U]) << 8U) |
           (static_cast<std::uint32_t>(data[2U]) << 16U) |
           (static_cast<std::uint32_t>(data[3U]) << 24U);
}

std::uint64_t read_u64_le(const std::uint8_t* data) noexcept {
    const std::uint64_t low = static_cast<std::uint64_t>(read_u32_le(data));
    const std::uint64_t high =
        static_cast<std::uint64_t>(read_u32_le(data + 4U));
    return low | (high << 32U);
}

bool range_is_zero(const std::uint8_t* data, std::size_t size) noexcept {
    for (std::size_t index = 0U; index < size; ++index) {
        if (data[index] != 0U) {
            return false;
        }
    }
    return true;
}

bool decode_bcd(std::uint8_t value, std::uint8_t& decoded) noexcept {
    const std::uint8_t high = static_cast<std::uint8_t>((value >> 4U) & 0x0fU);
    const std::uint8_t low = static_cast<std::uint8_t>(value & 0x0fU);
    if (high > 9U || low > 9U) {
        return false;
    }
    decoded = static_cast<std::uint8_t>(static_cast<std::uint8_t>(high * 10U) +
                                        low);
    return true;
}

bool is_leap_year(std::uint16_t year) noexcept {
    return ((year % 4U) == 0U && (year % 100U) != 0U) ||
           ((year % 400U) == 0U);
}

std::uint8_t days_in_month(std::uint16_t year, std::uint8_t month) noexcept {
    constexpr std::array<std::uint8_t, 12U> kDays = {
        31U, 28U, 31U, 30U, 31U, 30U, 31U, 31U, 30U, 31U, 30U, 31U};
    if (month == 2U && is_leap_year(year)) {
        return 29U;
    }
    return kDays[static_cast<std::size_t>(month - 1U)];
}

bool digest_matches(const std::uint8_t* data,
                    const Digest256& digest) noexcept {
    return crypto::constant_time_equal(data, digest.bytes.data(),
                                       digest.bytes.size());
}

Result audit_attribute_values(const Attributes& attributes,
                              const Policy& policy,
                              std::size_t flags_offset,
                              std::size_t xfrm_offset) noexcept {
    if ((attributes.flags & ~kKnownFlags) != 0U) {
        return failure(ErrorCode::ReservedAttributeSet, flags_offset,
                       "reserved SGX attribute flag is set");
    }
    if ((attributes.flags & kFlagDebug) != 0U) {
        return failure(ErrorCode::DebugAttributeSet, flags_offset,
                       "DEBUG attribute is forbidden in production");
    }
    if ((attributes.flags & kFlagMode64Bit) == 0U) {
        return failure(ErrorCode::Mode64BitRequired, flags_offset,
                       "MODE64BIT attribute is required in production");
    }
    if ((attributes.flags & kFlagProvisionKey) != 0U &&
        !policy.allow_provision_key) {
        return failure(ErrorCode::ProvisionKeyNotAllowed, flags_offset,
                       "PROVISIONKEY attribute is not authorized");
    }
    if ((attributes.flags & kFlagEinittokenKey) != 0U &&
        !policy.allow_einittoken_key) {
        return failure(ErrorCode::EinittokenKeyNotAllowed, flags_offset,
                       "EINITTOKENKEY attribute is not authorized");
    }
    if ((attributes.xfrm & ~kAllowedXfrm) != 0U) {
        return failure(ErrorCode::InvalidXfrmReservedBit, xfrm_offset,
                       "XFRM contains a reserved bit");
    }
    if ((attributes.xfrm & kXfrmBaseline) != kXfrmBaseline) {
        return failure(ErrorCode::XfrmSseRequired, xfrm_offset,
                       "XFRM must enable x87 and SSE");
    }
    if ((attributes.xfrm & kAvx512DependencyMask) != 0U &&
        (attributes.xfrm & kXfrmAvx) == 0U) {
        return failure(ErrorCode::XfrmAvx512Dependency, xfrm_offset,
                       "AVX-512 state requires the AVX XFRM bit");
    }
    return success();
}

Result audit_attributemask(const Attributes& attributes,
                           const Attributes& mask,
                           std::size_t mask_offset,
                           std::size_t mask_xfrm_offset) noexcept {
    if ((mask.flags & kRequiredAttributemaskFlags) !=
        kRequiredAttributemaskFlags) {
        return failure(
            ErrorCode::AttributemaskBypass, mask_offset,
            "ATTRIBUTEMASK must check DEBUG, MODE64BIT, PROVISIONKEY and "
            "EINITTOKENKEY");
    }
    if ((attributes.xfrm & ~mask.xfrm) != 0U) {
        return failure(ErrorCode::AttributemaskBypass, mask_xfrm_offset,
                       "ATTRIBUTEMASK.XFRM leaves a declared XFRM bit unchecked");
    }
    if ((mask.xfrm & kXfrmBaseline) != kXfrmBaseline) {
        return failure(ErrorCode::AttributemaskBypass, mask_xfrm_offset,
                       "ATTRIBUTEMASK.XFRM must check x87 and SSE");
    }
    if ((mask.xfrm & ~kAllowedXfrm) != 0U) {
        return failure(ErrorCode::InvalidXfrmReservedBit, mask_xfrm_offset,
                       "ATTRIBUTEMASK.XFRM contains a reserved bit");
    }
    return success();
}

bool cpusvn_at_least(const std::uint8_t* actual,
                     const std::array<std::uint8_t, 16U>& minimum) noexcept {
    for (std::size_t component = 0U; component < 8U; ++component) {
        const std::uint16_t actual_value =
            read_u16_le(actual + (component * 2U));
        const std::uint16_t minimum_value =
            read_u16_le(minimum.data() + (component * 2U));
        if (actual_value < minimum_value) {
            return false;
        }
    }
    return true;
}

}  // namespace

Result compute_sigstruct_signed_hash(const std::uint8_t* data,
                                     std::size_t size,
                                     Digest256& out) noexcept {
    if (data == nullptr) {
        return failure(ErrorCode::NullArgument, kNoOffset,
                       "SIGSTRUCT pointer is null");
    }
    if (size != kSigstructSize) {
        return failure(ErrorCode::InvalidSigstructSize, kNoOffset,
                       "SIGSTRUCT must be exactly 1808 bytes");
    }

    detail::Sha256 hasher;
    hasher.update(data, 128U);
    hasher.update(data + kOffsetBody, 128U);
    out = hasher.finish();
    return success();
}

Result verify_sigstruct(const std::uint8_t* data, std::size_t size,
                        const Policy& policy, SigstructInfo& info) noexcept {
    if (data == nullptr) {
        return failure(ErrorCode::NullArgument, kNoOffset,
                       "SIGSTRUCT pointer is null");
    }
    if (size != kSigstructSize) {
        return failure(ErrorCode::InvalidSigstructSize, kNoOffset,
                       "SIGSTRUCT must be exactly 1808 bytes");
    }

    if (!crypto::constant_time_equal(data + kOffsetHeader,
                                     kSigstructHeader.data(),
                                     kSigstructHeader.size())) {
        return failure(ErrorCode::InvalidSigstructHeader, kOffsetHeader,
                       "SIGSTRUCT HEADER does not match the SGX constant");
    }

    const std::uint32_t vendor = read_u32_le(data + kOffsetVendor);
    if (vendor != kVendorOpenSource && vendor != kVendorIntel) {
        return failure(ErrorCode::InvalidSigstructVendor, kOffsetVendor,
                       "SIGSTRUCT VENDOR must be 0x00000000 or 0x00008086");
    }

    std::uint8_t day = 0U;
    std::uint8_t month = 0U;
    std::uint8_t year_low = 0U;
    std::uint8_t year_high = 0U;
    if (!decode_bcd(data[kOffsetDate], day) ||
        !decode_bcd(data[kOffsetDate + 1U], month) ||
        !decode_bcd(data[kOffsetDate + 2U], year_low) ||
        !decode_bcd(data[kOffsetDate + 3U], year_high)) {
        return failure(ErrorCode::InvalidSigstructDate, kOffsetDate,
                       "SIGSTRUCT DATE is not valid packed BCD");
    }
    const std::uint16_t year =
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(year_high * 100U) +
                                   year_low);
    if (year < 1900U || year > 2099U || month < 1U || month > 12U ||
        day < 1U || day > days_in_month(year, month)) {
        return failure(ErrorCode::InvalidSigstructDate, kOffsetDate,
                       "SIGSTRUCT DATE is not a valid calendar date");
    }

    if (!crypto::constant_time_equal(data + kOffsetHeader2,
                                     kSigstructHeader2.data(),
                                     kSigstructHeader2.size())) {
        return failure(ErrorCode::InvalidSigstructHeader2, kOffsetHeader2,
                       "SIGSTRUCT HEADER2 does not match the SGX constant");
    }

    if (read_u32_le(data + kOffsetExponent) != 3U) {
        return failure(ErrorCode::InvalidSigstructExponent, kOffsetExponent,
                       "SIGSTRUCT EXPONENT must be 3");
    }

    if ((data[kOffsetModulus + kModulusSize - 1U] & 0x80U) == 0U) {
        return failure(ErrorCode::InvalidSigstructModulus, kOffsetModulus,
                       "SIGSTRUCT MODULUS must have its most significant bit "
                       "set");
    }

    const std::array<std::size_t, 4U> reserved_offsets = {
        kOffsetReserved1, kOffsetBodyReserved1, kOffsetBodyReserved2,
        kOffsetReserved4};
    const std::array<std::size_t, 4U> reserved_sizes = {
        kReserved1Size, kBodyReserved1Size, kBodyReserved2Size,
        kReserved4Size};
    for (std::size_t index = 0U; index < reserved_offsets.size(); ++index) {
        if (!range_is_zero(data + reserved_offsets[index],
                           reserved_sizes[index])) {
            return failure(ErrorCode::NonZeroReservedField,
                           reserved_offsets[index],
                           "SIGSTRUCT reserved padding must be zero");
        }
    }

    const std::uint32_t miscselect = read_u32_le(data + kOffsetMiscselect);
    if ((miscselect & ~kKnownMiscselect) != 0U) {
        return failure(ErrorCode::MiscselectReservedBit, kOffsetMiscselect,
                       "MISCSELECT contains a reserved bit");
    }
    if ((miscselect & ~policy.allowed_miscselect) != 0U) {
        return failure(ErrorCode::MiscselectNotAllowed, kOffsetMiscselect,
                       "MISCSELECT bit is not authorized by policy");
    }
    const std::uint32_t miscmask = read_u32_le(data + kOffsetMiscmask);
    if ((miscmask & ~kKnownMiscselect) != 0U) {
        return failure(ErrorCode::MiscselectReservedBit, kOffsetMiscmask,
                       "MISCMASK contains a reserved bit");
    }
    if ((miscselect & ~miscmask) != 0U) {
        return failure(ErrorCode::AttributemaskBypass, kOffsetMiscmask,
                       "MISCMASK must cover every declared MISCSELECT bit");
    }

    Attributes attributes;
    attributes.flags = read_u64_le(data + kOffsetAttributes);
    attributes.xfrm = read_u64_le(data + kOffsetXfrm);

    Attributes attributemask;
    attributemask.flags = read_u64_le(data + kOffsetAttributemask);
    attributemask.xfrm = read_u64_le(data + kOffsetAttributemaskXfrm);

    const Result value_audit =
        audit_attribute_values(attributes, policy, kOffsetAttributes,
                               kOffsetXfrm);
    if (!value_audit.ok()) {
        return value_audit;
    }

    const Result mask_audit =
        audit_attributemask(attributes, attributemask, kOffsetAttributemask,
                            kOffsetAttributemaskXfrm);
    if (!mask_audit.ok()) {
        return mask_audit;
    }

    const std::uint16_t isv_prodid = read_u16_le(data + kOffsetIsvProdId);
    if (isv_prodid != policy.isv_prod_id) {
        return failure(ErrorCode::IsvProductIdMismatch, kOffsetIsvProdId,
                       "SIGSTRUCT ISVPRODID does not match policy");
    }

    const std::uint16_t isvsvn = read_u16_le(data + kOffsetIsvSvn);
    if (isvsvn < policy.min_isvsvn) {
        return failure(ErrorCode::IsvSvnRollback, kOffsetIsvSvn,
                       "SIGSTRUCT ISVSVN is below the policy rollback floor");
    }

    const Digest256 mrsigner =
        crypto::sha256(data + kOffsetModulus, kModulusSize);
    bool signer_allowed = false;
    for (const Digest256& allowed : policy.allowed_mrsigners) {
        if (crypto::constant_time_equal(mrsigner.bytes.data(),
                                        allowed.bytes.data(),
                                        mrsigner.bytes.size())) {
            signer_allowed = true;
            break;
        }
    }
    if (!signer_allowed) {
        return failure(ErrorCode::UnauthorizedSigner, kOffsetModulus,
                       "SHA256(MODULUS) is not in the authorized MRSIGNER "
                       "allowlist");
    }

    Digest256 signed_hash;
    const Result hash_result =
        compute_sigstruct_signed_hash(data, size, signed_hash);
    if (!hash_result.ok()) {
        return hash_result;
    }

    SigstructInfo parsed;
    parsed.mrsigner = mrsigner;
    for (std::size_t index = 0U; index < parsed.enclave_hash.bytes.size();
         ++index) {
        parsed.enclave_hash.bytes[index] =
            data[kOffsetEnclaveHash + index];
    }
    parsed.signed_hash = signed_hash;
    parsed.attributes = attributes;
    parsed.attributemask = attributemask;
    parsed.miscselect = miscselect;
    parsed.miscmask = miscmask;
    parsed.isv_prodid = isv_prodid;
    parsed.isvsvn = isvsvn;
    parsed.date_year = year;
    parsed.date_month = month;
    parsed.date_day = day;

    info = parsed;
    return success();
}

Result verify_einittoken(const std::uint8_t* data, std::size_t size,
                         const SigstructInfo& sigstruct, const Policy& policy,
                         const std::uint8_t* einittoken_key,
                         std::size_t key_size,
                         EinittokenInfo& info) noexcept {
    if (data == nullptr || einittoken_key == nullptr) {
        return failure(ErrorCode::NullArgument, kNoOffset,
                       "EINITTOKEN or key pointer is null");
    }
    if (size != kEinittokenSize) {
        return failure(ErrorCode::InvalidEinittokenSize, kNoOffset,
                       "EINITTOKEN must be exactly 304 bytes");
    }
    if (key_size != 16U) {
        return failure(ErrorCode::InvalidKeySize, kNoOffset,
                       "EINITTOKEN_KEY must be exactly 16 bytes");
    }

    if (read_u32_le(data + kOffsetTokenValid) != 1U) {
        return failure(ErrorCode::InvalidEinittokenValid, kOffsetTokenValid,
                       "EINITTOKEN VALID must be 1");
    }

    const std::array<std::size_t, 4U> reserved_offsets = {
        kOffsetTokenReserved1, kOffsetTokenReserved2, kOffsetTokenReserved3,
        kOffsetTokenReserved4};
    const std::array<std::size_t, 4U> reserved_sizes = {
        kTokenReserved1Size, kTokenReserved2Size, kTokenReserved3Size,
        kTokenReserved4Size};
    for (std::size_t index = 0U; index < reserved_offsets.size(); ++index) {
        if (!range_is_zero(data + reserved_offsets[index],
                           reserved_sizes[index])) {
            return failure(ErrorCode::NonZeroReservedField,
                           reserved_offsets[index],
                           "EINITTOKEN reserved padding must be zero");
        }
    }

    Attributes token_attributes;
    token_attributes.flags = read_u64_le(data + kOffsetTokenAttributes);
    token_attributes.xfrm = read_u64_le(data + kOffsetTokenXfrm);

    if ((token_attributes.flags & kFlagDebug) != 0U) {
        return failure(ErrorCode::EinittokenDebugSet, kOffsetTokenAttributes,
                       "EINITTOKEN must not enable DEBUG");
    }
    const Result token_value_audit =
        audit_attribute_values(token_attributes, policy,
                               kOffsetTokenAttributes, kOffsetTokenXfrm);
    if (!token_value_audit.ok()) {
        return token_value_audit;
    }

    if (!digest_matches(data + kOffsetTokenMrenclave,
                        sigstruct.enclave_hash)) {
        return failure(ErrorCode::MrenclaveMismatch, kOffsetTokenMrenclave,
                       "EINITTOKEN.MRENCLAVE does not match "
                       "SIGSTRUCT.ENCLAVEHASH");
    }
    if (!digest_matches(data + kOffsetTokenMrsigner, sigstruct.mrsigner)) {
        return failure(ErrorCode::EinittokenMrsignerMismatch,
                       kOffsetTokenMrsigner,
                       "EINITTOKEN.MRSIGNER does not match "
                       "SHA256(SIGSTRUCT.MODULUS)");
    }
    if (((token_attributes.flags & sigstruct.attributemask.flags) !=
         (sigstruct.attributes.flags & sigstruct.attributemask.flags)) ||
        ((token_attributes.xfrm & sigstruct.attributemask.xfrm) !=
         (sigstruct.attributes.xfrm & sigstruct.attributemask.xfrm))) {
        return failure(ErrorCode::EinittokenAttributesMismatch,
                       kOffsetTokenAttributes,
                       "EINITTOKEN.ATTRIBUTES does not match SIGSTRUCT "
                       "ATTRIBUTES under ATTRIBUTEMASK");
    }

    if (!cpusvn_at_least(data + kOffsetTokenCpusvn, policy.min_cpusvn)) {
        return failure(ErrorCode::CpusvnRollback, kOffsetTokenCpusvn,
                       "EINITTOKEN.CPUSVNLE is below the platform TCB "
                       "baseline");
    }

    const std::array<std::uint8_t, 16U> computed_mac =
        crypto::aes128_cmac(einittoken_key, data, kCmacInputSize);
    if (!crypto::constant_time_equal(computed_mac.data(),
                                     data + kOffsetTokenMac,
                                     computed_mac.size())) {
        return failure(ErrorCode::CmacMismatch, kOffsetTokenMac,
                       "EINITTOKEN AES-128-CMAC authentication failed");
    }

    EinittokenInfo parsed;
    parsed.attributes = token_attributes;
    for (std::size_t index = 0U; index < parsed.mrenclave.bytes.size();
         ++index) {
        parsed.mrenclave.bytes[index] = data[kOffsetTokenMrenclave + index];
    }
    for (std::size_t index = 0U; index < parsed.mrsigner.bytes.size();
         ++index) {
        parsed.mrsigner.bytes[index] = data[kOffsetTokenMrsigner + index];
    }
    for (std::size_t index = 0U; index < parsed.cpusvnle.size(); ++index) {
        parsed.cpusvnle[index] = data[kOffsetTokenCpusvn + index];
    }
    parsed.isv_prodid = read_u16_le(data + kOffsetTokenIsvProdId);
    parsed.isvsvn = read_u16_le(data + kOffsetTokenIsvSvn);
    parsed.computed_mac = computed_mac;

    info = parsed;
    return success();
}

Result verify_launch(const std::uint8_t* sigstruct_data,
                     std::size_t sigstruct_size,
                     const std::uint8_t* einittoken_data,
                     std::size_t einittoken_size, const Policy& policy,
                     const std::uint8_t* einittoken_key,
                     std::size_t key_size, SigstructInfo& sigstruct_info,
                     EinittokenInfo& einittoken_info) noexcept {
    const Result sigstruct_result =
        verify_sigstruct(sigstruct_data, sigstruct_size, policy,
                         sigstruct_info);
    if (!sigstruct_result.ok()) {
        return sigstruct_result;
    }
    return verify_einittoken(einittoken_data, einittoken_size,
                             sigstruct_info, policy, einittoken_key, key_size,
                             einittoken_info);
}

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok:
            return "Ok";
        case ErrorCode::NullArgument:
            return "NullArgument";
        case ErrorCode::InvalidSigstructSize:
            return "InvalidSigstructSize";
        case ErrorCode::InvalidEinittokenSize:
            return "InvalidEinittokenSize";
        case ErrorCode::InvalidKeySize:
            return "InvalidKeySize";
        case ErrorCode::InvalidSigstructHeader:
            return "InvalidSigstructHeader";
        case ErrorCode::InvalidSigstructVendor:
            return "InvalidSigstructVendor";
        case ErrorCode::InvalidSigstructHeader2:
            return "InvalidSigstructHeader2";
        case ErrorCode::InvalidSigstructExponent:
            return "InvalidSigstructExponent";
        case ErrorCode::InvalidSigstructModulus:
            return "InvalidSigstructModulus";
        case ErrorCode::NonZeroReservedField:
            return "NonZeroReservedField";
        case ErrorCode::InvalidSigstructDate:
            return "InvalidSigstructDate";
        case ErrorCode::IsvProductIdMismatch:
            return "IsvProductIdMismatch";
        case ErrorCode::IsvSvnRollback:
            return "IsvSvnRollback";
        case ErrorCode::UnauthorizedSigner:
            return "UnauthorizedSigner";
        case ErrorCode::ReservedAttributeSet:
            return "ReservedAttributeSet";
        case ErrorCode::DebugAttributeSet:
            return "DebugAttributeSet";
        case ErrorCode::Mode64BitRequired:
            return "Mode64BitRequired";
        case ErrorCode::ProvisionKeyNotAllowed:
            return "ProvisionKeyNotAllowed";
        case ErrorCode::EinittokenKeyNotAllowed:
            return "EinittokenKeyNotAllowed";
        case ErrorCode::AttributemaskBypass:
            return "AttributemaskBypass";
        case ErrorCode::InvalidXfrmReservedBit:
            return "InvalidXfrmReservedBit";
        case ErrorCode::XfrmSseRequired:
            return "XfrmSseRequired";
        case ErrorCode::XfrmAvx512Dependency:
            return "XfrmAvx512Dependency";
        case ErrorCode::MiscselectReservedBit:
            return "MiscselectReservedBit";
        case ErrorCode::MiscselectNotAllowed:
            return "MiscselectNotAllowed";
        case ErrorCode::InvalidEinittokenValid:
            return "InvalidEinittokenValid";
        case ErrorCode::EinittokenDebugSet:
            return "EinittokenDebugSet";
        case ErrorCode::MrenclaveMismatch:
            return "MrenclaveMismatch";
        case ErrorCode::EinittokenMrsignerMismatch:
            return "EinittokenMrsignerMismatch";
        case ErrorCode::EinittokenAttributesMismatch:
            return "EinittokenAttributesMismatch";
        case ErrorCode::CpusvnRollback:
            return "CpusvnRollback";
        case ErrorCode::CmacMismatch:
            return "CmacMismatch";
    }
    return "Unknown";
}

}  // namespace sgxverify
