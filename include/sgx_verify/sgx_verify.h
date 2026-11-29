#ifndef SGX_VERIFY_SGX_VERIFY_H
#define SGX_VERIFY_SGX_VERIFY_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sgxverify {

constexpr std::size_t kSigstructSize = 1808U;
constexpr std::size_t kEinittokenSize = 304U;
constexpr std::size_t kNoOffset = static_cast<std::size_t>(-1);

struct Digest256 {
    std::array<std::uint8_t, 32U> bytes{};

    bool operator==(const Digest256& other) const noexcept {
        return bytes == other.bytes;
    }
    bool operator!=(const Digest256& other) const noexcept {
        return !(*this == other);
    }
};

enum class ErrorCode : std::uint8_t {
    Ok = 0,
    NullArgument,
    InvalidSigstructSize,
    InvalidEinittokenSize,
    InvalidKeySize,
    InvalidSigstructHeader,
    InvalidSigstructVendor,
    InvalidSigstructHeader2,
    InvalidSigstructExponent,
    InvalidSigstructModulus,
    NonZeroReservedField,
    InvalidSigstructDate,
    IsvProductIdMismatch,
    IsvSvnRollback,
    UnauthorizedSigner,
    ReservedAttributeSet,
    DebugAttributeSet,
    Mode64BitRequired,
    ProvisionKeyNotAllowed,
    EinittokenKeyNotAllowed,
    AttributemaskBypass,
    InvalidXfrmReservedBit,
    XfrmSseRequired,
    XfrmAvx512Dependency,
    MiscselectReservedBit,
    MiscselectNotAllowed,
    InvalidEinittokenValid,
    EinittokenDebugSet,
    MrenclaveMismatch,
    EinittokenMrsignerMismatch,
    EinittokenAttributesMismatch,
    CpusvnRollback,
    CmacMismatch
};

struct Result {
    ErrorCode code{ErrorCode::Ok};
    std::size_t offset{kNoOffset};
    const char* message{""};

    bool ok() const noexcept {
        return code == ErrorCode::Ok;
    }
    explicit operator bool() const noexcept {
        return ok();
    }
};

struct Attributes {
    std::uint64_t flags{0U};
    std::uint64_t xfrm{0U};
};

struct Policy {
    std::uint16_t isv_prod_id{0U};
    std::uint16_t min_isvsvn{0U};
    std::array<std::uint8_t, 16U> min_cpusvn{};
    std::vector<Digest256> allowed_mrsigners{};
    bool allow_provision_key{false};
    bool allow_einittoken_key{false};
    std::uint32_t allowed_miscselect{0x1U};
};

struct SigstructInfo {
    Digest256 mrsigner{};
    Digest256 enclave_hash{};
    Digest256 signed_hash{};
    Attributes attributes{};
    Attributes attributemask{};
    std::uint32_t miscselect{0U};
    std::uint32_t miscmask{0U};
    std::uint16_t isv_prodid{0U};
    std::uint16_t isvsvn{0U};
    std::uint16_t date_year{0U};
    std::uint8_t date_month{0U};
    std::uint8_t date_day{0U};
};

struct EinittokenInfo {
    Attributes attributes{};
    Digest256 mrenclave{};
    Digest256 mrsigner{};
    std::array<std::uint8_t, 16U> cpusvnle{};
    std::uint16_t isv_prodid{0U};
    std::uint16_t isvsvn{0U};
    std::array<std::uint8_t, 16U> computed_mac{};
};

Result verify_sigstruct(const std::uint8_t* data, std::size_t size,
                        const Policy& policy, SigstructInfo& info) noexcept;

inline Result verify_sigstruct(
    const std::array<std::uint8_t, kSigstructSize>& data,
    const Policy& policy, SigstructInfo& info) noexcept {
    return verify_sigstruct(data.data(), data.size(), policy, info);
}

Result verify_einittoken(const std::uint8_t* data, std::size_t size,
                         const SigstructInfo& sigstruct, const Policy& policy,
                         const std::uint8_t* einittoken_key,
                         std::size_t key_size,
                         EinittokenInfo& info) noexcept;

inline Result verify_einittoken(
    const std::array<std::uint8_t, kEinittokenSize>& data,
    const SigstructInfo& sigstruct, const Policy& policy,
    const std::array<std::uint8_t, 16U>& einittoken_key,
    EinittokenInfo& info) noexcept {
    return verify_einittoken(data.data(), data.size(), sigstruct, policy,
                             einittoken_key.data(), einittoken_key.size(), info);
}

Result verify_launch(const std::uint8_t* sigstruct_data,
                     std::size_t sigstruct_size,
                     const std::uint8_t* einittoken_data,
                     std::size_t einittoken_size, const Policy& policy,
                     const std::uint8_t* einittoken_key,
                     std::size_t key_size, SigstructInfo& sigstruct_info,
                     EinittokenInfo& einittoken_info) noexcept;

inline Result verify_launch(
    const std::array<std::uint8_t, kSigstructSize>& sigstruct_data,
    const std::array<std::uint8_t, kEinittokenSize>& einittoken_data,
    const Policy& policy,
    const std::array<std::uint8_t, 16U>& einittoken_key,
    SigstructInfo& sigstruct_info, EinittokenInfo& einittoken_info) noexcept {
    return verify_launch(sigstruct_data.data(), sigstruct_data.size(),
                         einittoken_data.data(), einittoken_data.size(), policy,
                         einittoken_key.data(), einittoken_key.size(),
                         sigstruct_info, einittoken_info);
}

// Computes SHA-256 over the canonical SIGSTRUCT signed domain:
// SIGSTRUCT[0..127] || SIGSTRUCT[900..1027].
Result compute_sigstruct_signed_hash(const std::uint8_t* data,
                                     std::size_t size,
                                     Digest256& out) noexcept;

const char* error_code_name(ErrorCode code) noexcept;

namespace crypto {

Digest256 sha256(const std::uint8_t* data, std::size_t size) noexcept;

std::array<std::uint8_t, 16U> aes128_cmac(
    const std::uint8_t key[16U], const std::uint8_t* data,
    std::size_t size) noexcept;

bool constant_time_equal(const std::uint8_t* lhs, const std::uint8_t* rhs,
                         std::size_t size) noexcept;

}  // namespace crypto

}  // namespace sgxverify

#endif
