#include "sgx_verify/sgx_verify.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK_TRUE(condition)                                                \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(condition)) {                                                  \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,     \
                         #condition);                                       \
            ++g_failures;                                                    \
        }                                                                    \
    } while (false)

#define CHECK_RESULT(expression, expected)                                   \
    do {                                                                     \
        const ::sgxverify::Result result_ = (expression);                    \
        ++g_checks;                                                          \
        if (result_.code != (expected)) {                                    \
            std::fprintf(stderr, "FAIL %s:%d: got %s (%s), expected %s\n",   \
                         __FILE__, __LINE__,                                 \
                         ::sgxverify::error_code_name(result_.code),         \
                         result_.message,                                    \
                         ::sgxverify::error_code_name(expected));            \
            ++g_failures;                                                    \
        }                                                                    \
    } while (false)

std::uint8_t hex_nibble(char value) {
    if (value >= '0' && value <= '9') {
        return static_cast<std::uint8_t>(value - '0');
    }
    if (value >= 'a' && value <= 'f') {
        return static_cast<std::uint8_t>(value - 'a' + 10);
    }
    if (value >= 'A' && value <= 'F') {
        return static_cast<std::uint8_t>(value - 'A' + 10);
    }
    return 0U;
}

std::uint8_t hex_byte(const char* text) {
    return static_cast<std::uint8_t>(
        static_cast<std::uint8_t>(hex_nibble(text[0]) << 4U) |
        hex_nibble(text[1]));
}

template <std::size_t Size>
std::array<std::uint8_t, Size> from_hex(const char* hex) {
    std::array<std::uint8_t, Size> output{};
    for (std::size_t index = 0U; index < Size; ++index) {
        output[index] = hex_byte(hex + (index * 2U));
    }
    return output;
}

sgxverify::Digest256 digest_from_hex(const char* hex) {
    sgxverify::Digest256 digest{};
    digest.bytes = from_hex<32U>(hex);
    return digest;
}

void put_u16_le(std::uint8_t* data, std::uint16_t value) {
    data[0U] = static_cast<std::uint8_t>(value & 0xffU);
    data[1U] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
}

void put_u32_le(std::uint8_t* data, std::uint32_t value) {
    for (std::size_t index = 0U; index < 4U; ++index) {
        data[index] = static_cast<std::uint8_t>(
            (value >> (index * 8U)) & 0xffU);
    }
}

void put_u64_le(std::uint8_t* data, std::uint64_t value) {
    for (std::size_t index = 0U; index < 8U; ++index) {
        data[index] = static_cast<std::uint8_t>(
            (value >> (index * 8U)) & 0xffU);
    }
}

std::uint8_t to_bcd(std::uint8_t value) {
    return static_cast<std::uint8_t>(
        static_cast<std::uint8_t>((value / 10U) << 4U) |
        static_cast<std::uint8_t>(value % 10U));
}

void put_bcd_date(std::uint8_t* data, std::uint16_t year, std::uint8_t month,
                  std::uint8_t day) {
    data[0U] = to_bcd(day);
    data[1U] = to_bcd(month);
    data[2U] = to_bcd(static_cast<std::uint8_t>(year % 100U));
    data[3U] = to_bcd(static_cast<std::uint8_t>(year / 100U));
}

void copy_bytes(std::uint8_t* destination, const std::uint8_t* source,
                std::size_t size) {
    for (std::size_t index = 0U; index < size; ++index) {
        destination[index] = source[index];
    }
}

constexpr std::size_t kModulusOffset = 128U;
constexpr std::size_t kAttributesOffset = 928U;
constexpr std::size_t kXfrmOffset = 936U;
constexpr std::size_t kAttributemaskOffset = 944U;
constexpr std::size_t kAttributemaskXfrmOffset = 952U;
constexpr std::size_t kEnclaveHashOffset = 960U;
constexpr std::size_t kIsvProdIdOffset = 1024U;
constexpr std::size_t kIsvSvnOffset = 1026U;
constexpr std::size_t kTokenAttributesOffset = 48U;
constexpr std::size_t kTokenXfrmOffset = 56U;
constexpr std::size_t kTokenMrenclaveOffset = 64U;
constexpr std::size_t kTokenMrsignerOffset = 128U;
constexpr std::size_t kTokenCpusvnOffset = 192U;
constexpr std::size_t kTokenIsvProdIdOffset = 208U;
constexpr std::size_t kTokenIsvSvnOffset = 210U;
constexpr std::size_t kTokenKeyIdOffset = 256U;
constexpr std::size_t kTokenMacOffset = 288U;

constexpr std::uint64_t kFlagInit = std::uint64_t{1U} << 0U;
constexpr std::uint64_t kFlagDebug = std::uint64_t{1U} << 1U;
constexpr std::uint64_t kFlagMode64Bit = std::uint64_t{1U} << 2U;
constexpr std::uint64_t kFlagProvisionKey = std::uint64_t{1U} << 4U;
constexpr std::uint64_t kFlagEinittokenKey = std::uint64_t{1U} << 5U;
constexpr std::uint64_t kRequiredMaskFlags =
    kFlagDebug | kFlagMode64Bit | kFlagProvisionKey | kFlagEinittokenKey;

sgxverify::Digest256 sha_string(const char* text, std::size_t size) {
    return sgxverify::crypto::sha256(
        reinterpret_cast<const std::uint8_t*>(text), size);
}

std::array<std::uint8_t, sgxverify::kSigstructSize> make_sigstruct() {
    std::array<std::uint8_t, sgxverify::kSigstructSize> sig{};

    const std::array<std::uint8_t, 16U> header = {
        0x06U, 0x00U, 0x00U, 0x00U, 0xe1U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U};
    const std::array<std::uint8_t, 16U> header2 = {
        0x01U, 0x01U, 0x00U, 0x00U, 0x60U, 0x00U, 0x00U, 0x00U,
        0x60U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U};
    copy_bytes(sig.data(), header.data(), header.size());
    copy_bytes(sig.data() + 24U, header2.data(), header2.size());

    put_u32_le(sig.data() + 16U, 0x00008086U);
    put_bcd_date(sig.data() + 20U, 2026U, 11U, 30U);

    for (std::size_t index = 0U; index < 384U; ++index) {
        sig[kModulusOffset + index] =
            static_cast<std::uint8_t>(((index * 7U) + 11U) & 0xffU);
    }
    sig[kModulusOffset + 383U] = 0xc1U;
    put_u32_le(sig.data() + 512U, 3U);

    put_u32_le(sig.data() + 900U, 0U);
    put_u32_le(sig.data() + 904U, 0U);

    put_u64_le(sig.data() + kAttributesOffset,
               kFlagInit | kFlagMode64Bit);
    put_u64_le(sig.data() + kXfrmOffset, 0x00000003U);
    put_u64_le(sig.data() + kAttributemaskOffset, kRequiredMaskFlags);
    put_u64_le(sig.data() + kAttributemaskXfrmOffset, 0x00000003U);

    const sgxverify::Digest256 enclave_hash =
        sha_string("enclave-measurement-v1", 22U);
    copy_bytes(sig.data() + kEnclaveHashOffset, enclave_hash.bytes.data(),
               enclave_hash.bytes.size());
    put_u16_le(sig.data() + kIsvProdIdOffset, 42U);
    put_u16_le(sig.data() + kIsvSvnOffset, 7U);
    return sig;
}

sgxverify::Policy make_policy(
    const std::array<std::uint8_t, sgxverify::kSigstructSize>& sig,
    std::uint16_t product_id = 42U, std::uint16_t minimum_svn = 5U) {
    sgxverify::Policy policy;
    policy.isv_prod_id = product_id;
    policy.min_isvsvn = minimum_svn;
    policy.min_cpusvn = std::array<std::uint8_t, 16U>{};
    policy.allowed_mrsigners.push_back(
        sgxverify::crypto::sha256(sig.data() + kModulusOffset, 384U));
    policy.allowed_miscselect = 0x00000001U;
    policy.allow_provision_key = false;
    policy.allow_einittoken_key = false;
    return policy;
}

std::array<std::uint8_t, 16U> make_key() {
    return from_hex<16U>("2b7e151628aed2a6abf7158809cf4f3c");
}

void refresh_token_mac(std::array<std::uint8_t, sgxverify::kEinittokenSize>&
                           token,
                       const std::array<std::uint8_t, 16U>& key) {
    const std::array<std::uint8_t, 16U> mac =
        sgxverify::crypto::aes128_cmac(key.data(), token.data(), 288U);
    copy_bytes(token.data() + kTokenMacOffset, mac.data(), mac.size());
}

std::array<std::uint8_t, sgxverify::kEinittokenSize> make_token(
    const std::array<std::uint8_t, sgxverify::kSigstructSize>& sig,
    const std::array<std::uint8_t, 16U>& key) {
    std::array<std::uint8_t, sgxverify::kEinittokenSize> token{};
    put_u32_le(token.data() + 0U, 1U);

    put_u64_le(token.data() + kTokenAttributesOffset,
               kFlagInit | kFlagMode64Bit);
    put_u64_le(token.data() + kTokenXfrmOffset, 0x00000003U);

    copy_bytes(token.data() + kTokenMrenclaveOffset,
               sig.data() + kEnclaveHashOffset, 32U);

    const sgxverify::Digest256 mrsigner =
        sgxverify::crypto::sha256(sig.data() + kModulusOffset, 384U);
    copy_bytes(token.data() + kTokenMrsignerOffset, mrsigner.bytes.data(),
               mrsigner.bytes.size());

    for (std::size_t index = 0U; index < 32U; ++index) {
        token[kTokenKeyIdOffset + index] =
            static_cast<std::uint8_t>((index * 5U) + 1U);
    }
    put_u16_le(token.data() + kTokenIsvProdIdOffset, 42U);
    put_u16_le(token.data() + kTokenIsvSvnOffset, 7U);
    refresh_token_mac(token, key);
    return token;
}

void test_crypto_vectors() {
    const sgxverify::Digest256 empty =
        sgxverify::crypto::sha256(nullptr, 0U);
    CHECK_TRUE(empty ==
               digest_from_hex("e3b0c44298fc1c149afbf4c8996fb924"
                               "27ae41e4649b934ca495991b7852b855"));

    const sgxverify::Digest256 abc =
        sha_string("abc", 3U);
    CHECK_TRUE(abc ==
               digest_from_hex("ba7816bf8f01cfea414140de5dae2223"
                               "b00361a396177a9cb410ff61f20015ad"));

    const auto key = from_hex<16U>("2b7e151628aed2a6abf7158809cf4f3c");
    CHECK_TRUE(sgxverify::crypto::aes128_cmac(key.data(), nullptr, 0U) ==
               from_hex<16U>("bb1d6929e95937287fa37d129b756746"));

    const auto message16 =
        from_hex<16U>("6bc1bee22e409f96e93d7e117393172a");
    CHECK_TRUE(sgxverify::crypto::aes128_cmac(key.data(), message16.data(),
                                              message16.size()) ==
               from_hex<16U>("070a16b46b4d4144f79bdd9dd04a287c"));

    const auto message40 = from_hex<40U>(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef");
    CHECK_TRUE(sgxverify::crypto::aes128_cmac(key.data(), message40.data(),
                                              message40.size()) ==
               from_hex<16U>("dfa66747de9ae63030ca32611497c827"));

    const auto message64 = from_hex<64U>(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710");
    CHECK_TRUE(sgxverify::crypto::aes128_cmac(key.data(), message64.data(),
                                              message64.size()) ==
               from_hex<16U>("51f0bebf7e3b9d92fc49741779363cfe"));
}

void test_valid_launch() {
    auto sig = make_sigstruct();
    const auto policy = make_policy(sig);
    const auto key = make_key();
    auto token = make_token(sig, key);

    sgxverify::SigstructInfo sig_info;
    sgxverify::EinittokenInfo token_info;

    CHECK_RESULT(sgxverify::verify_launch(sig, token, policy, key, sig_info,
                                          token_info),
                 sgxverify::ErrorCode::Ok);
    CHECK_TRUE(sig_info.mrsigner ==
               sgxverify::crypto::sha256(sig.data() + kModulusOffset, 384U));
    CHECK_TRUE(sig_info.isv_prodid == 42U);
    CHECK_TRUE(sig_info.isvsvn == 7U);
    CHECK_TRUE(sig_info.date_year == 2026U);
    CHECK_TRUE(sig_info.date_month == 11U);
    CHECK_TRUE(sig_info.date_day == 30U);

    sgxverify::Digest256 direct_hash;
    CHECK_RESULT(
        sgxverify::compute_sigstruct_signed_hash(sig.data(), sig.size(),
                                                 direct_hash),
        sgxverify::ErrorCode::Ok);
    CHECK_TRUE(sig_info.signed_hash == direct_hash);

    std::array<std::uint8_t, 256U> signed_domain{};
    copy_bytes(signed_domain.data(), sig.data(), 128U);
    copy_bytes(signed_domain.data() + 128U, sig.data() + 900U, 128U);
    CHECK_TRUE(direct_hash ==
               sgxverify::crypto::sha256(signed_domain.data(),
                                         signed_domain.size()));

    for (std::size_t index = 0U; index < 16U; ++index) {
        CHECK_TRUE(token_info.computed_mac[index] ==
                   token[kTokenMacOffset + index]);
    }
}

void test_sigstruct_header_tampering() {
    sgxverify::SigstructInfo info;

    auto sig = make_sigstruct();
    sig[0U] ^= 0x01U;
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::InvalidSigstructHeader);

    sig = make_sigstruct();
    put_u32_le(sig.data() + 16U, 0x00001234U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::InvalidSigstructVendor);

    sig = make_sigstruct();
    sig[24U] ^= 0x01U;
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::InvalidSigstructHeader2);

    sig = make_sigstruct();
    put_u32_le(sig.data() + 512U, 17U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::InvalidSigstructExponent);

    sig = make_sigstruct();
    sig[kModulusOffset + 383U] = 0x41U;
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::InvalidSigstructModulus);

    sig = make_sigstruct();
    sig[100U] = 0xa5U;
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::NonZeroReservedField);

    sig = make_sigstruct();
    sig[920U] = 0x01U;
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::NonZeroReservedField);

    sig = make_sigstruct();
    sig[1030U] = 0x01U;
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::NonZeroReservedField);

    sig = make_sigstruct();
    sig[20U] = 0xa0U;
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::InvalidSigstructDate);

    sig = make_sigstruct();
    put_bcd_date(sig.data() + 20U, 2026U, 13U, 1U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::InvalidSigstructDate);

    sig = make_sigstruct();
    put_bcd_date(sig.data() + 20U, 2023U, 2U, 29U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::InvalidSigstructDate);

    sig = make_sigstruct();
    put_bcd_date(sig.data() + 20U, 2024U, 2U, 29U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::Ok);
    CHECK_TRUE(info.date_year == 2024U && info.date_month == 2U &&
               info.date_day == 29U);

}

void test_version_and_signer_policy() {
    sgxverify::SigstructInfo info;

    auto sig = make_sigstruct();
    put_u16_le(sig.data() + kIsvProdIdOffset, 43U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::IsvProductIdMismatch);

    sig = make_sigstruct();
    put_u16_le(sig.data() + kIsvSvnOffset, 6U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct(), 42U, 7U),
                                    info),
        sgxverify::ErrorCode::IsvSvnRollback);

    sig = make_sigstruct();
    auto policy = make_policy(sig);
    policy.allowed_mrsigners.clear();
    policy.allowed_mrsigners.push_back(digest_from_hex(
        "11111111111111111111111111111111"
        "11111111111111111111111111111111"));
    CHECK_RESULT(sgxverify::verify_sigstruct(sig, policy, info),
                 sgxverify::ErrorCode::UnauthorizedSigner);
}

void test_attribute_policy() {
    sgxverify::SigstructInfo info;

    auto sig = make_sigstruct();
    put_u64_le(sig.data() + kAttributesOffset,
               kFlagInit | kFlagMode64Bit | kFlagDebug);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::DebugAttributeSet);

    sig = make_sigstruct();
    put_u64_le(sig.data() + kAttributesOffset, kFlagInit);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::Mode64BitRequired);

    sig = make_sigstruct();
    put_u64_le(sig.data() + kAttributesOffset,
               kFlagInit | kFlagMode64Bit | kFlagProvisionKey);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::ProvisionKeyNotAllowed);

    sig = make_sigstruct();
    put_u64_le(sig.data() + kAttributesOffset,
               kFlagInit | kFlagMode64Bit | kFlagEinittokenKey);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::EinittokenKeyNotAllowed);

    sig = make_sigstruct();
    put_u64_le(sig.data() + kAttributesOffset,
               kFlagInit | kFlagMode64Bit | (std::uint64_t{1U} << 3U));
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::ReservedAttributeSet);

    sig = make_sigstruct();
    put_u64_le(sig.data() + kAttributemaskOffset,
               kRequiredMaskFlags & ~kFlagDebug);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::AttributemaskBypass);

    sig = make_sigstruct();
    put_u64_le(sig.data() + kAttributemaskOffset,
               kRequiredMaskFlags & ~kFlagProvisionKey);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::AttributemaskBypass);

    sig = make_sigstruct();
    put_u64_le(sig.data() + kAttributemaskOffset,
               kRequiredMaskFlags & ~kFlagMode64Bit);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::AttributemaskBypass);

    sig = make_sigstruct();
    put_u64_le(sig.data() + kAttributemaskOffset,
               kRequiredMaskFlags & ~kFlagEinittokenKey);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::AttributemaskBypass);
}

void test_xfrm_policy() {
    sgxverify::SigstructInfo info;

    auto sig = make_sigstruct();
    put_u64_le(sig.data() + kXfrmOffset, 0x00000001U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::XfrmSseRequired);

    sig = make_sigstruct();
    put_u64_le(sig.data() + kXfrmOffset, 0x00000023U);
    put_u64_le(sig.data() + kAttributemaskXfrmOffset, 0x00000023U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::XfrmAvx512Dependency);

    sig = make_sigstruct();
    put_u64_le(sig.data() + kXfrmOffset, 0x00000043U);
    put_u64_le(sig.data() + kAttributemaskXfrmOffset, 0x00000043U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::XfrmAvx512Dependency);

    sig = make_sigstruct();
    put_u64_le(sig.data() + kXfrmOffset, 0x00000403U);
    put_u64_le(sig.data() + kAttributemaskXfrmOffset, 0x00000403U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::InvalidXfrmReservedBit);

    sig = make_sigstruct();
    put_u64_le(sig.data() + kXfrmOffset, 0x0000000bU);
    put_u64_le(sig.data() + kAttributemaskXfrmOffset, 0x0000000bU);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::InvalidXfrmReservedBit);

    sig = make_sigstruct();
    put_u64_le(sig.data() + kXfrmOffset, 0x00000007U);
    put_u64_le(sig.data() + kAttributemaskXfrmOffset, 0x00000003U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::AttributemaskBypass);

    sig = make_sigstruct();
    put_u64_le(sig.data() + kXfrmOffset, 0x00000007U);
    put_u64_le(sig.data() + kAttributemaskXfrmOffset, 0x00000007U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::Ok);
}

void test_miscselect_policy() {
    sgxverify::SigstructInfo info;

    auto sig = make_sigstruct();
    put_u32_le(sig.data() + 900U, 0x00000002U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::MiscselectReservedBit);

    sig = make_sigstruct();
    put_u32_le(sig.data() + 900U, 0x00000001U);
    auto policy = make_policy(sig);
    policy.allowed_miscselect = 0U;
    CHECK_RESULT(sgxverify::verify_sigstruct(sig, policy, info),
                 sgxverify::ErrorCode::MiscselectNotAllowed);

    sig = make_sigstruct();
    put_u32_le(sig.data() + 900U, 0x00000001U);
    put_u32_le(sig.data() + 904U, 0x00000001U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::Ok);

    sig = make_sigstruct();
    put_u32_le(sig.data() + 900U, 0x00000001U);
    put_u32_le(sig.data() + 904U, 0x00000000U);
    CHECK_RESULT(
        sgxverify::verify_sigstruct(sig, make_policy(make_sigstruct()), info),
        sgxverify::ErrorCode::AttributemaskBypass);
}

void test_einittoken_checks() {
    auto sig = make_sigstruct();
    auto policy = make_policy(sig);
    const auto key = make_key();
    auto token = make_token(sig, key);

    sgxverify::SigstructInfo sig_info;
    sgxverify::EinittokenInfo token_info;
    CHECK_RESULT(sgxverify::verify_sigstruct(sig, policy, sig_info),
                 sgxverify::ErrorCode::Ok);

    auto bad = token;
    put_u32_le(bad.data() + 0U, 0U);
    CHECK_RESULT(
        sgxverify::verify_einittoken(bad, sig_info, policy, key, token_info),
        sgxverify::ErrorCode::InvalidEinittokenValid);

    bad = token;
    bad[10U] = 0x01U;
    CHECK_RESULT(
        sgxverify::verify_einittoken(bad, sig_info, policy, key, token_info),
        sgxverify::ErrorCode::NonZeroReservedField);

    bad = token;
    bad[kTokenMrenclaveOffset] ^= 0x01U;
    refresh_token_mac(bad, key);
    CHECK_RESULT(
        sgxverify::verify_einittoken(bad, sig_info, policy, key, token_info),
        sgxverify::ErrorCode::MrenclaveMismatch);

    bad = token;
    bad[kTokenMrsignerOffset] ^= 0x01U;
    refresh_token_mac(bad, key);
    CHECK_RESULT(
        sgxverify::verify_einittoken(bad, sig_info, policy, key, token_info),
        sgxverify::ErrorCode::EinittokenMrsignerMismatch);

    bad = token;
    put_u64_le(bad.data() + kTokenAttributesOffset,
               kFlagInit | kFlagMode64Bit | kFlagDebug);
    refresh_token_mac(bad, key);
    CHECK_RESULT(
        sgxverify::verify_einittoken(bad, sig_info, policy, key, token_info),
        sgxverify::ErrorCode::EinittokenDebugSet);

    bad = token;
    bad[kTokenKeyIdOffset] ^= 0x01U;
    CHECK_RESULT(
        sgxverify::verify_einittoken(bad, sig_info, policy, key, token_info),
        sgxverify::ErrorCode::CmacMismatch);

    bad = token;
    bad[kTokenMacOffset] ^= 0x01U;
    CHECK_RESULT(
        sgxverify::verify_einittoken(bad, sig_info, policy, key, token_info),
        sgxverify::ErrorCode::CmacMismatch);

    const auto wrong_key = from_hex<16U>(
        "000102030405060708090a0b0c0d0e0f");
    CHECK_RESULT(
        sgxverify::verify_einittoken(token, sig_info, policy, wrong_key,
                                     token_info),
        sgxverify::ErrorCode::CmacMismatch);
}

void test_einittoken_attributes_and_cpusvn() {
    auto sig = make_sigstruct();
    put_u64_le(sig.data() + kAttributemaskOffset,
               kRequiredMaskFlags | kFlagInit);
    const auto policy = make_policy(sig);
    const auto key = make_key();
    auto token = make_token(sig, key);

    sgxverify::SigstructInfo sig_info;
    sgxverify::EinittokenInfo token_info;
    CHECK_RESULT(sgxverify::verify_sigstruct(sig, policy, sig_info),
                 sgxverify::ErrorCode::Ok);

    auto bad = token;
    put_u64_le(bad.data() + kTokenAttributesOffset, kFlagMode64Bit);
    refresh_token_mac(bad, key);
    CHECK_RESULT(
        sgxverify::verify_einittoken(bad, sig_info, policy, key, token_info),
        sgxverify::ErrorCode::EinittokenAttributesMismatch);

    auto sig_with_pkru = make_sigstruct();
    put_u64_le(sig_with_pkru.data() + kXfrmOffset, 0x00000203U);
    put_u64_le(sig_with_pkru.data() + kAttributemaskXfrmOffset, 0x00000203U);
    sgxverify::SigstructInfo pkru_sig_info;
    CHECK_RESULT(sgxverify::verify_sigstruct(sig_with_pkru, policy,
                                            pkru_sig_info),
                 sgxverify::ErrorCode::Ok);
    auto pkru_token = make_token(sig_with_pkru, key);
    refresh_token_mac(pkru_token, key);
    CHECK_RESULT(
        sgxverify::verify_einittoken(pkru_token, pkru_sig_info, policy, key,
                                     token_info),
        sgxverify::ErrorCode::EinittokenAttributesMismatch);

    auto rollback_policy = policy;
    rollback_policy.min_cpusvn[0U] = 5U;
    rollback_policy.min_cpusvn[1U] = 0U;
    bad = token;
    refresh_token_mac(bad, key);
    CHECK_RESULT(
        sgxverify::verify_einittoken(bad, sig_info, rollback_policy, key,
                                     token_info),
        sgxverify::ErrorCode::CpusvnRollback);

    bad = token;
    bad[kTokenCpusvnOffset + 1U] = 0x01U;
    refresh_token_mac(bad, key);
    CHECK_RESULT(
        sgxverify::verify_einittoken(bad, sig_info, policy, key, token_info),
        sgxverify::ErrorCode::Ok);

    auto rollback_policy2 = policy;
    rollback_policy2.min_cpusvn[0U] = 0U;
    rollback_policy2.min_cpusvn[1U] = 0U;
    bad = token;
    bad[kTokenCpusvnOffset] = 0x01U;
    refresh_token_mac(bad, key);
    CHECK_RESULT(
        sgxverify::verify_einittoken(bad, sig_info, rollback_policy2, key,
                                     token_info),
        sgxverify::ErrorCode::Ok);
}

void test_lengths_and_null_arguments() {
    auto sig = make_sigstruct();
    auto policy = make_policy(sig);
    const auto key = make_key();
    auto token = make_token(sig, key);
    sgxverify::SigstructInfo sig_info;
    sgxverify::EinittokenInfo token_info;

    CHECK_RESULT(sgxverify::verify_sigstruct(nullptr, 1808U, policy, sig_info),
                 sgxverify::ErrorCode::NullArgument);
    CHECK_RESULT(sgxverify::verify_sigstruct(sig.data(), 1807U, policy,
                                            sig_info),
                 sgxverify::ErrorCode::InvalidSigstructSize);

    CHECK_RESULT(sgxverify::verify_sigstruct(sig, policy, sig_info),
                 sgxverify::ErrorCode::Ok);
    CHECK_RESULT(
        sgxverify::verify_einittoken(token.data(), 303U, sig_info, policy,
                                     key.data(), key.size(), token_info),
        sgxverify::ErrorCode::InvalidEinittokenSize);
    CHECK_RESULT(
        sgxverify::verify_einittoken(token.data(), token.size(), sig_info,
                                     policy, key.data(), 15U, token_info),
        sgxverify::ErrorCode::InvalidKeySize);
    CHECK_RESULT(
        sgxverify::verify_einittoken(nullptr, token.size(), sig_info, policy,
                                     key.data(), key.size(), token_info),
        sgxverify::ErrorCode::NullArgument);
    CHECK_RESULT(
        sgxverify::verify_einittoken(token.data(), token.size(), sig_info,
                                     policy, nullptr, key.size(), token_info),
        sgxverify::ErrorCode::NullArgument);
}

void test_signed_hash_changes_with_body() {
    auto sig = make_sigstruct();
    sgxverify::Digest256 before{};
    sgxverify::Digest256 after{};
    CHECK_RESULT(
        sgxverify::compute_sigstruct_signed_hash(sig.data(), sig.size(),
                                                 before),
        sgxverify::ErrorCode::Ok);

    put_u16_le(sig.data() + kIsvSvnOffset, 8U);
    CHECK_RESULT(
        sgxverify::compute_sigstruct_signed_hash(sig.data(), sig.size(),
                                                 after),
        sgxverify::ErrorCode::Ok);
    CHECK_TRUE(before != after);
}

}  // namespace

int main() {
    test_crypto_vectors();
    test_valid_launch();
    test_sigstruct_header_tampering();
    test_version_and_signer_policy();
    test_attribute_policy();
    test_xfrm_policy();
    test_miscselect_policy();
    test_einittoken_checks();
    test_einittoken_attributes_and_cpusvn();
    test_lengths_and_null_arguments();
    test_signed_hash_changes_with_body();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("All %d checks passed\n", g_checks);
    return 0;
}
