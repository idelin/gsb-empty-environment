#include "dcap/quote.hpp"
#include "dcap/sha256.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(
    bool condition,
    const char* expression,
    const char* file,
    int line) {
    if (!condition) {
        std::cerr << file << ':' << line << ": CHECK failed: "
                  << expression << '\n';
        ++g_failures;
    }
}

#define CHECK(...) \
    check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__)

using Bytes = std::vector<std::uint8_t>;

std::uint8_t nibble(char value) {
    if (value >= '0' && value <= '9') {
        return static_cast<std::uint8_t>(value - '0');
    }
    if (value >= 'a' && value <= 'f') {
        return static_cast<std::uint8_t>(value - 'a' + 10);
    }
    if (value >= 'A' && value <= 'F') {
        return static_cast<std::uint8_t>(value - 'A' + 10);
    }
    return 0;
}

dcap::Sha256Digest digest_from_hex(const char* hex) {
    dcap::Sha256Digest digest{};
    for (std::size_t index = 0; index < digest.size(); ++index) {
        const std::uint8_t high = nibble(hex[index * 2U]);
        const std::uint8_t low = nibble(hex[(index * 2U) + 1U]);
        digest[index] = static_cast<std::uint8_t>(
            static_cast<std::uint8_t>(high << 4U) | low);
    }
    return digest;
}

void put_le16(Bytes& bytes, std::size_t offset, std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0x00ffU);
    bytes[offset + 1U] =
        static_cast<std::uint8_t>((value >> 8U) & 0x00ffU);
}

void put_le32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    for (std::size_t index = 0; index < 4U; ++index) {
        bytes[offset + index] = static_cast<std::uint8_t>(
            (value >> (8U * static_cast<unsigned>(index))) & 0x000000ffU);
    }
}

void put_le64(Bytes& bytes, std::size_t offset, std::uint64_t value) {
    for (std::size_t index = 0; index < 8U; ++index) {
        bytes[offset + index] = static_cast<std::uint8_t>(
            (value >> (8U * static_cast<unsigned>(index))) &
            0x00000000000000ffULL);
    }
}

void append_le16(Bytes& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0x00ffU));
    bytes.push_back(
        static_cast<std::uint8_t>((value >> 8U) & 0x00ffU));
}

void append_le32(Bytes& bytes, std::uint32_t value) {
    for (std::size_t index = 0; index < 4U; ++index) {
        bytes.push_back(static_cast<std::uint8_t>(
            (value >> (8U * static_cast<unsigned>(index))) & 0x000000ffU));
    }
}

void fill_bytes(
    Bytes& bytes,
    std::size_t offset,
    std::size_t count,
    std::uint8_t seed) {
    for (std::size_t index = 0; index < count; ++index) {
        bytes[offset + index] =
            static_cast<std::uint8_t>(seed + static_cast<std::uint8_t>(index));
    }
}

template <std::size_t Size>
void write_array(
    Bytes& bytes,
    std::size_t offset,
    const std::array<std::uint8_t, Size>& value) {
    for (std::size_t index = 0; index < Size; ++index) {
        bytes[offset + index] = value[index];
    }
}

void write_bytes(Bytes& bytes, std::size_t offset, const Bytes& value) {
    for (std::size_t index = 0; index < value.size(); ++index) {
        bytes[offset + index] = value[index];
    }
}

template <std::size_t Size>
std::array<std::uint8_t, Size> make_pattern(std::uint8_t seed) {
    std::array<std::uint8_t, Size> value{};
    for (std::size_t index = 0; index < Size; ++index) {
        value[index] =
            static_cast<std::uint8_t>(seed + static_cast<std::uint8_t>(index));
    }
    return value;
}

struct BuiltQuote {
    Bytes bytes;
    bool tdx = false;
    std::uint16_t version = 3;
    std::uint32_t tee_type = 0;
    dcap::ReportData64 expected_report_data{};
    dcap::Measurement32 mr_enclave{};
    dcap::Measurement48 mr_td{};
    std::array<std::uint8_t, 16> tee_tcb_svn{};
    std::uint16_t isv_svn = 5;
    dcap::PublicKey64 attestation_key{};
    dcap::Signature64 isv_signature{};
    dcap::Signature64 qe_signature{};
    Bytes qe_auth_data;
    std::uint16_t qe_cert_data_type = 5;
    Bytes qe_cert_data;

    std::size_t report_size() const {
        return tdx ? dcap::kTdx10ReportBodySize : dcap::kSgxReportBodySize;
    }

    std::size_t report_end() const {
        return dcap::kQuoteHeaderSize + report_size();
    }

    std::size_t auth_offset() const {
        return report_end() + 4U;
    }

    std::size_t qe_report_offset() const {
        return auth_offset() + 128U;
    }

    std::size_t qe_report_data_offset() const {
        return qe_report_offset() + 320U;
    }

    std::size_t qe_auth_size_offset() const {
        return auth_offset() + 576U;
    }

    std::size_t qe_cert_size_offset() const {
        return auth_offset() + 580U + qe_auth_data.size() + 2U;
    }
};

Bytes build_header(const BuiltQuote& quote) {
    Bytes header(dcap::kQuoteHeaderSize, 0U);
    put_le16(header, 0U, quote.version);
    put_le16(header, 2U, dcap::kAttKeyTypeEcdsaP256);
    put_le32(header, 4U, quote.tee_type);
    put_le16(header, 8U, 4U);
    put_le16(header, 10U, 7U);
    write_array(header, 12U, dcap::kIntelQeVendorId);
    fill_bytes(header, 28U, 16U, 0x90U);
    return header;
}

Bytes build_sgx_report_body(const BuiltQuote& quote) {
    Bytes body(dcap::kSgxReportBodySize, 0U);
    fill_bytes(body, 0U, 16U, 0x10U);
    put_le32(body, 16U, 0U);
    put_le64(body, 48U, 0U);
    put_le64(body, 56U, 0U);
    write_array(body, 64U, quote.mr_enclave);
    fill_bytes(body, 128U, 32U, 0x80U);
    put_le16(body, 256U, 1U);
    put_le16(body, 258U, quote.isv_svn);
    write_array(body, 320U, quote.expected_report_data);
    return body;
}

Bytes build_tdx_report_body(const BuiltQuote& quote) {
    Bytes body(dcap::kTdx10ReportBodySize, 0U);
    write_array(body, 0U, quote.tee_tcb_svn);
    fill_bytes(body, 16U, 48U, 0x20U);
    fill_bytes(body, 64U, 48U, 0x60U);
    put_le64(body, 112U, 0U);
    put_le64(body, 120U, 0U);
    put_le64(body, 128U, 0x0000000000000003ULL);
    write_array(body, 136U, quote.mr_td);
    fill_bytes(body, 184U, 48U, 0xb0U);
    fill_bytes(body, 232U, 48U, 0xd0U);
    fill_bytes(body, 280U, 48U, 0xe0U);
    fill_bytes(body, 328U, 48U, 0x70U);
    fill_bytes(body, 376U, 48U, 0x71U);
    fill_bytes(body, 424U, 48U, 0x72U);
    fill_bytes(body, 472U, 48U, 0x73U);
    write_array(body, 520U, quote.expected_report_data);
    return body;
}

Bytes build_auth_data(BuiltQuote& quote) {
    dcap::Sha256 sha;
    sha.update(quote.attestation_key.data(), quote.attestation_key.size());
    sha.update(quote.qe_auth_data.data(), quote.qe_auth_data.size());
    const dcap::Sha256Digest binding = sha.finalize();

    Bytes qe_report(dcap::kSgxReportBodySize, 0U);
    fill_bytes(qe_report, 0U, 16U, 0x30U);
    for (std::size_t index = 0; index < binding.size(); ++index) {
        qe_report[320U + index] = binding[index];
    }

    Bytes auth(580U, 0U);
    fill_bytes(auth, 0U, 64U, 0x11U);
    quote.isv_signature = make_pattern<64>(0x11U);
    write_array(auth, 64U, quote.attestation_key);
    write_bytes(auth, 128U, qe_report);
    fill_bytes(auth, 512U, 64U, 0x55U);
    quote.qe_signature = make_pattern<64>(0x55U);
    put_le32(
        auth,
        576U,
        static_cast<std::uint32_t>(quote.qe_auth_data.size()));
    auth.insert(
        auth.end(),
        quote.qe_auth_data.begin(),
        quote.qe_auth_data.end());
    append_le16(auth, quote.qe_cert_data_type);
    append_le32(
        auth,
        static_cast<std::uint32_t>(quote.qe_cert_data.size()));
    auth.insert(auth.end(), quote.qe_cert_data.begin(), quote.qe_cert_data.end());
    return auth;
}

BuiltQuote build_quote(bool tdx, std::uint16_t version = 0U) {
    BuiltQuote quote;
    quote.tdx = tdx;
    quote.version =
        version == 0U ? (tdx ? dcap::kQuoteVersion4 : dcap::kQuoteVersion3)
                      : version;
    quote.tee_type = tdx ? dcap::kTeeTypeTdx10 : dcap::kTeeTypeSgx;
    quote.expected_report_data = make_pattern<64>(0xc0U);
    quote.mr_enclave = make_pattern<32>(0x40U);
    quote.mr_td = make_pattern<48>(0xa0U);
    quote.tee_tcb_svn[0] = 3U;
    quote.tee_tcb_svn[1] = 1U;
    quote.attestation_key = make_pattern<64>(0x18U);
    quote.qe_auth_data.resize(32U);
    fill_bytes(quote.qe_auth_data, 0U, quote.qe_auth_data.size(), 0xe8U);
    quote.qe_cert_data.resize(24U);
    fill_bytes(quote.qe_cert_data, 0U, quote.qe_cert_data.size(), 0xf0U);

    const Bytes header = build_header(quote);
    const Bytes body =
        tdx ? build_tdx_report_body(quote) : build_sgx_report_body(quote);
    Bytes auth = build_auth_data(quote);

    quote.bytes.insert(quote.bytes.end(), header.begin(), header.end());
    quote.bytes.insert(quote.bytes.end(), body.begin(), body.end());
    append_le32(
        quote.bytes,
        static_cast<std::uint32_t>(auth.size()));
    quote.bytes.insert(quote.bytes.end(), auth.begin(), auth.end());
    return quote;
}

dcap::QuotePolicy make_policy(const BuiltQuote& quote) {
    dcap::QuotePolicy policy;
    policy.expected_report_data = quote.expected_report_data;
    policy.allowed_mr_enclave.push_back(quote.mr_enclave);
    policy.allowed_mr_td.push_back(quote.mr_td);
    policy.minimum_tee_tcb_svn = quote.tee_tcb_svn;
    policy.minimum_isv_svn = quote.isv_svn;
    return policy;
}

bool has_error(
    const std::vector<dcap::Diagnostic>& diagnostics,
    dcap::ErrorCode code) {
    return std::any_of(
        diagnostics.begin(),
        diagnostics.end(),
        [code](const dcap::Diagnostic& diagnostic) {
            return diagnostic.code == code;
        });
}

struct Spy {
    int quote_calls = 0;
    int qe_calls = 0;
    bool quote_result = true;
    bool qe_result = true;
    dcap::QuoteSignatureInput quote_input{};
    dcap::QeSignatureInput qe_input{};
    Bytes qe_cert_data;
};

dcap::Verifier make_verifier(Spy& spy) {
    dcap::Verifier verifier;
    verifier.quote_signature = [&spy](const dcap::QuoteSignatureInput& input) {
        ++spy.quote_calls;
        spy.quote_input = input;
        return spy.quote_result;
    };
    verifier.qe_signature = [&spy](const dcap::QeSignatureInput& input) {
        ++spy.qe_calls;
        spy.qe_input = input;
        if (input.qe_cert_data_size != 0U) {
            spy.qe_cert_data.assign(
                input.qe_cert_data,
                input.qe_cert_data + input.qe_cert_data_size);
        }
        return spy.qe_result;
    };
    return verifier;
}

void test_sha256_vectors() {
    const dcap::Sha256Digest empty = dcap::Sha256::hash(nullptr, 0U);
    CHECK(empty == digest_from_hex(
        "e3b0c44298fc1c149afbf4c8996fb924"
        "27ae41e4649b934ca495991b7852b855"));

    const std::string abc = "abc";
    const dcap::Sha256Digest abc_digest = dcap::Sha256::hash(
        reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size());
    CHECK(abc_digest == digest_from_hex(
        "ba7816bf8f01cfea414140de5dae2223"
        "b00361a396177a9cb410ff61f20015ad"));

    const std::string long_message =
        "abcdbcdecdefdefgefghfghighijhijk"
        "ijkljklmklmnlmnomnopnopq";
    const dcap::Sha256Digest long_digest = dcap::Sha256::hash(
        reinterpret_cast<const std::uint8_t*>(long_message.data()),
        long_message.size());
    CHECK(long_digest == digest_from_hex(
        "248d6a61d20638b8e5c026930c3e6039"
        "a33ce45964ff2167f6ecedd419db06c1"));

    std::array<std::uint8_t, 1000> chunk{};
    chunk.fill(static_cast<std::uint8_t>('a'));
    dcap::Sha256 sha;
    for (std::size_t index = 0; index < 1000U; ++index) {
        sha.update(chunk.data(), chunk.size());
    }
    CHECK(sha.finalize() == digest_from_hex(
        "cdc76e5c9914fb9281a1c7e284d73e67"
        "f1809a48a497200e046d39ccc7112cd0"));
}

void test_parse_sgx_v3() {
    BuiltQuote quote = build_quote(false);
    const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
    CHECK(parsed.ok());
    CHECK(parsed.quote.header.version == 3U);
    CHECK(parsed.quote.header.tee_type == dcap::kTeeTypeSgx);
    CHECK(parsed.quote.report_body.type == dcap::ReportBodyType::Sgx);
    CHECK(parsed.quote.report_body.sgx.mr_enclave == quote.mr_enclave);
    CHECK(parsed.quote.report_body.sgx.isv_prod_id == 1U);
    CHECK(parsed.quote.report_body.sgx.isv_svn == quote.isv_svn);
    CHECK(parsed.quote.report_body.sgx.report_data == quote.expected_report_data);
    CHECK(parsed.quote.auth_data.ecdsa_attestation_key == quote.attestation_key);
    CHECK(parsed.quote.auth_data.qe_auth_data == quote.qe_auth_data);
    CHECK(parsed.quote.auth_data.qe_cert_data_type == quote.qe_cert_data_type);
    CHECK(parsed.quote.auth_data.qe_cert_data == quote.qe_cert_data);
    CHECK(parsed.quote.signature_data_length ==
          quote.bytes.size() - quote.auth_offset());
}

void test_parse_tdx_v4() {
    BuiltQuote quote = build_quote(true);
    const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
    CHECK(parsed.ok());
    CHECK(parsed.quote.header.version == 4U);
    CHECK(parsed.quote.header.tee_type == dcap::kTeeTypeTdx10);
    CHECK(parsed.quote.report_body.type == dcap::ReportBodyType::Tdx10);
    CHECK(parsed.quote.report_body.tdx.tee_tcb_svn == quote.tee_tcb_svn);
    CHECK(parsed.quote.report_body.tdx.mr_seam[0] == 0x20U);
    CHECK(parsed.quote.report_body.tdx.mr_signer_seam[0] == 0x60U);
    CHECK(parsed.quote.report_body.tdx.seam_attributes == 0U);
    CHECK(parsed.quote.report_body.tdx.td_attributes == 0U);
    CHECK(parsed.quote.report_body.tdx.xfam == 3U);
    CHECK(parsed.quote.report_body.tdx.mr_td == quote.mr_td);
    CHECK(parsed.quote.report_body.tdx.report_data ==
          quote.expected_report_data);
    CHECK(parsed.quote.report_body.tdx.rtmr[0][0] == 0x70U);
    CHECK(parsed.quote.report_body.tdx.rtmr[1][0] == 0x71U);
    CHECK(parsed.quote.report_body.tdx.rtmr[2][0] == 0x72U);
    CHECK(parsed.quote.report_body.tdx.rtmr[3][0] == 0x73U);
}

void test_parse_sgx_v4() {
    BuiltQuote quote = build_quote(false, dcap::kQuoteVersion4);
    const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
    CHECK(parsed.ok());
    CHECK(parsed.quote.header.version == 4U);
    CHECK(parsed.quote.report_body.type == dcap::ReportBodyType::Sgx);
}

void test_full_chain_sgx_v3() {
    BuiltQuote quote = build_quote(false);
    dcap::QuotePolicy policy = make_policy(quote);
    Spy spy;
    dcap::Verifier verifier = make_verifier(spy);
    const dcap::VerificationResult result =
        dcap::verify_quote(quote.bytes, policy, verifier);

    CHECK(result.ok());
    CHECK(result.diagnostics.empty());
    CHECK(spy.quote_calls == 1);
    CHECK(spy.qe_calls == 1);
    CHECK(spy.quote_input.signature == quote.isv_signature);
    CHECK(spy.quote_input.attestation_public_key == quote.attestation_key);
    CHECK(spy.qe_input.signature == quote.qe_signature);
    CHECK(spy.qe_input.qe_cert_data_type == quote.qe_cert_data_type);
    CHECK(spy.qe_cert_data == quote.qe_cert_data);

    const dcap::Sha256Digest expected_quote_digest =
        dcap::Sha256::hash(quote.bytes.data(), quote.report_end());
    CHECK(result.quote_digest == expected_quote_digest);
    CHECK(spy.quote_input.digest == expected_quote_digest);

    const dcap::Sha256Digest expected_qe_digest = dcap::Sha256::hash(
        quote.bytes.data() + quote.qe_report_offset(),
        dcap::kSgxReportBodySize);
    CHECK(result.qe_report_digest == expected_qe_digest);
    CHECK(spy.qe_input.digest == expected_qe_digest);
}

void test_full_chain_tdx_v4() {
    BuiltQuote quote = build_quote(true);
    dcap::QuotePolicy policy = make_policy(quote);
    Spy spy;
    dcap::Verifier verifier = make_verifier(spy);
    const dcap::VerificationResult result =
        dcap::verify_quote(quote.bytes, policy, verifier);

    CHECK(result.ok());
    CHECK(spy.quote_calls == 1);
    CHECK(spy.qe_calls == 1);
    const dcap::Sha256Digest expected_quote_digest =
        dcap::Sha256::hash(quote.bytes.data(), quote.report_end());
    CHECK(result.quote_digest == expected_quote_digest);
}

void test_full_chain_sgx_v4() {
    BuiltQuote quote = build_quote(false, dcap::kQuoteVersion4);
    dcap::QuotePolicy policy = make_policy(quote);
    Spy spy;
    dcap::Verifier verifier = make_verifier(spy);
    const dcap::VerificationResult result =
        dcap::verify_quote(quote.bytes, policy, verifier);
    CHECK(result.ok());
    CHECK(spy.quote_calls == 1);
    CHECK(spy.qe_calls == 1);
}

void test_header_rejections() {
    {
        BuiltQuote quote = build_quote(false);
        put_le16(quote.bytes, 0U, 5U);
        const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
        CHECK(has_error(parsed.diagnostics, dcap::ErrorCode::UnsupportedQuoteVersion));
    }
    {
        BuiltQuote quote = build_quote(true);
        put_le16(quote.bytes, 0U, 3U);
        const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
        CHECK(has_error(parsed.diagnostics, dcap::ErrorCode::UnsupportedTeeType));
    }
    {
        BuiltQuote quote = build_quote(true);
        put_le32(quote.bytes, 4U, 0x00000082U);
        const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
        CHECK(has_error(parsed.diagnostics, dcap::ErrorCode::UnsupportedTeeType));
    }
    {
        BuiltQuote quote = build_quote(false);
        put_le16(quote.bytes, 2U, 1U);
        const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
        CHECK(has_error(
            parsed.diagnostics,
            dcap::ErrorCode::UnsupportedAttestationKeyType));
    }
    {
        BuiltQuote quote = build_quote(false);
        quote.bytes[12U] ^= 0xffU;
        const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
        CHECK(has_error(parsed.diagnostics, dcap::ErrorCode::QeVendorIdMismatch));
    }
    {
        const dcap::ParseResult parsed = dcap::parse_quote(nullptr, 0U);
        CHECK(has_error(parsed.diagnostics, dcap::ErrorCode::NullInput));
    }
    {
        const std::array<std::uint8_t, 8> short_quote{};
        const dcap::ParseResult parsed =
            dcap::parse_quote(short_quote.data(), short_quote.size());
        CHECK(has_error(parsed.diagnostics, dcap::ErrorCode::InputTooShort));
    }
}

void test_report_body_truncation() {
    BuiltQuote quote = build_quote(false);
    quote.bytes.resize(dcap::kQuoteHeaderSize + 100U);
    const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
    CHECK(has_error(parsed.diagnostics, dcap::ErrorCode::TruncatedReportBody));

    BuiltQuote no_length = build_quote(false);
    no_length.bytes.resize(no_length.report_end() + 2U);
    const dcap::ParseResult missing =
        dcap::parse_quote(no_length.bytes);
    CHECK(has_error(
        missing.diagnostics,
        dcap::ErrorCode::MissingSignatureLength));
}

void test_signature_length_smuggling() {
    {
        BuiltQuote quote = build_quote(false);
        quote.bytes.push_back(0xaaU);
        const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
        CHECK(has_error(
            parsed.diagnostics,
            dcap::ErrorCode::SignatureLengthTrailingBytes));
    }
    {
        BuiltQuote quote = build_quote(false);
        const std::size_t original_length =
            quote.bytes.size() - quote.auth_offset();
        quote.bytes.push_back(0xaaU);
        put_le32(
            quote.bytes,
            quote.report_end(),
            static_cast<std::uint32_t>(original_length + 1U));
        const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
        CHECK(has_error(
            parsed.diagnostics,
            dcap::ErrorCode::QeCertDataTrailingBytes));
    }
    {
        BuiltQuote quote = build_quote(false);
        quote.bytes.pop_back();
        const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
        CHECK(has_error(
            parsed.diagnostics,
            dcap::ErrorCode::SignatureLengthTruncated));
    }
}

void test_nested_auth_boundaries() {
    {
        BuiltQuote quote = build_quote(true);
        put_le32(quote.bytes, quote.qe_auth_size_offset(), 0xffffffffU);
        const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
        CHECK(has_error(
            parsed.diagnostics,
            dcap::ErrorCode::QeAuthDataSizeOutOfRange));
    }
    {
        BuiltQuote quote = build_quote(true);
        const std::uint32_t cert_size = static_cast<std::uint32_t>(
            quote.qe_cert_data.size() + 1U);
        put_le32(quote.bytes, quote.qe_cert_size_offset(), cert_size);
        const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
        CHECK(has_error(
            parsed.diagnostics,
            dcap::ErrorCode::QeCertDataLengthOutOfRange));
    }
    {
        BuiltQuote quote = build_quote(true);
        const std::uint32_t cert_size = static_cast<std::uint32_t>(
            quote.qe_cert_data.size() - 1U);
        put_le32(quote.bytes, quote.qe_cert_size_offset(), cert_size);
        const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
        CHECK(has_error(
            parsed.diagnostics,
            dcap::ErrorCode::QeCertDataTrailingBytes));
    }
    {
        BuiltQuote quote = build_quote(false);
        const std::size_t short_auth_size = 100U;
        quote.bytes.resize(quote.auth_offset() + short_auth_size);
        put_le32(
            quote.bytes,
            quote.report_end(),
            static_cast<std::uint32_t>(short_auth_size));
        const dcap::ParseResult parsed = dcap::parse_quote(quote.bytes);
        CHECK(has_error(parsed.diagnostics, dcap::ErrorCode::AuthDataTooShort));
    }
}

void test_debug_bits() {
    {
        BuiltQuote quote = build_quote(false);
        const std::uint64_t attributes =
            static_cast<std::uint64_t>(dcap::kSgxFlagDebug);
        put_le64(quote.bytes, dcap::kQuoteHeaderSize + 48U, attributes);
        dcap::QuotePolicy policy = make_policy(quote);
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(result.diagnostics, dcap::ErrorCode::DebugFlagSet));
        CHECK(spy.quote_calls == 0);
    }
    {
        BuiltQuote quote = build_quote(true);
        put_le64(
            quote.bytes,
            dcap::kQuoteHeaderSize + 120U,
            static_cast<std::uint64_t>(dcap::kTdxAttributeDebug));
        dcap::QuotePolicy policy = make_policy(quote);
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(result.diagnostics, dcap::ErrorCode::DebugFlagSet));
    }
    {
        BuiltQuote quote = build_quote(false);
        put_le64(
            quote.bytes,
            quote.qe_report_offset() + 48U,
            static_cast<std::uint64_t>(dcap::kSgxFlagDebug));
        dcap::QuotePolicy policy = make_policy(quote);
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(
            result.diagnostics,
            dcap::ErrorCode::QeReportDebugFlagSet));
    }
}

void test_qe_report_data_binding() {
    {
        BuiltQuote quote = build_quote(false);
        quote.bytes[quote.qe_report_data_offset()] ^= 0x01U;
        dcap::QuotePolicy policy = make_policy(quote);
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(
            result.diagnostics,
            dcap::ErrorCode::QeReportDataBindingMismatch));
        CHECK(spy.quote_calls == 0);
    }
    {
        BuiltQuote quote = build_quote(true);
        quote.bytes[quote.qe_report_data_offset() + 40U] = 0x7fU;
        dcap::QuotePolicy policy = make_policy(quote);
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(
            result.diagnostics,
            dcap::ErrorCode::QeReportDataPaddingNonZero));
    }
    {
        BuiltQuote quote = build_quote(false);
        quote.bytes[quote.auth_offset() + 64U] ^= 0x01U;
        dcap::QuotePolicy policy = make_policy(quote);
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(
            result.diagnostics,
            dcap::ErrorCode::QeReportDataBindingMismatch));
    }
    {
        BuiltQuote quote = build_quote(true);
        quote.bytes[quote.auth_offset() + 580U] ^= 0x80U;
        dcap::QuotePolicy policy = make_policy(quote);
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(
            result.diagnostics,
            dcap::ErrorCode::QeReportDataBindingMismatch));
    }
}

void test_policy_rejections() {
    {
        BuiltQuote quote = build_quote(false);
        const std::size_t offset = dcap::kQuoteHeaderSize + 320U;
        quote.bytes[offset] ^= 0x01U;
        dcap::QuotePolicy policy = make_policy(quote);
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(result.diagnostics, dcap::ErrorCode::ReportDataMismatch));
    }
    {
        BuiltQuote quote = build_quote(false);
        dcap::QuotePolicy policy = make_policy(quote);
        policy.allowed_mr_enclave.clear();
        policy.allowed_mr_enclave.push_back(make_pattern<32>(0x01U));
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(
            result.diagnostics,
            dcap::ErrorCode::MeasurementNotAllowed));
    }
    {
        BuiltQuote quote = build_quote(true);
        dcap::QuotePolicy policy = make_policy(quote);
        policy.allowed_mr_td.clear();
        policy.allowed_mr_td.push_back(make_pattern<48>(0x01U));
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(
            result.diagnostics,
            dcap::ErrorCode::MeasurementNotAllowed));
    }
    {
        BuiltQuote quote = build_quote(false);
        dcap::QuotePolicy policy = make_policy(quote);
        policy.expected_report_data.reset();
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(
            result.diagnostics,
            dcap::ErrorCode::ExpectedReportDataNotConfigured));
    }
}

void test_svn_rollback() {
    {
        BuiltQuote quote = build_quote(true);
        quote.bytes[dcap::kQuoteHeaderSize] = 2U;
        dcap::QuotePolicy policy = make_policy(quote);
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(
            result.diagnostics,
            dcap::ErrorCode::TeeTcbSvnBelowMinimum));
    }
    {
        BuiltQuote quote = build_quote(false);
        put_le16(quote.bytes, dcap::kQuoteHeaderSize + 258U, 4U);
        dcap::QuotePolicy policy = make_policy(quote);
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(
            result.diagnostics,
            dcap::ErrorCode::IsvSvnBelowMinimum));
    }
}

void test_signature_callbacks() {
    {
        BuiltQuote quote = build_quote(false);
        dcap::QuotePolicy policy = make_policy(quote);
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        spy.quote_result = false;
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(
            result.diagnostics,
            dcap::ErrorCode::QuoteSignatureRejected));
        CHECK(spy.quote_calls == 1);
        CHECK(spy.qe_calls == 1);
    }
    {
        BuiltQuote quote = build_quote(true);
        dcap::QuotePolicy policy = make_policy(quote);
        Spy spy;
        dcap::Verifier verifier = make_verifier(spy);
        spy.qe_result = false;
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(
            result.diagnostics,
            dcap::ErrorCode::QeSignatureRejected));
    }
    {
        BuiltQuote quote = build_quote(false);
        dcap::QuotePolicy policy = make_policy(quote);
        const dcap::Verifier verifier;
        const dcap::VerificationResult result =
            dcap::verify_quote(quote.bytes, policy, verifier);
        CHECK(!result.ok());
        CHECK(has_error(
            result.diagnostics,
            dcap::ErrorCode::MissingQuoteSignatureVerifier));
        CHECK(has_error(
            result.diagnostics,
            dcap::ErrorCode::MissingQeSignatureVerifier));
    }
}

} // namespace

int main() {
    test_sha256_vectors();
    test_parse_sgx_v3();
    test_parse_tdx_v4();
    test_parse_sgx_v4();
    test_full_chain_sgx_v3();
    test_full_chain_tdx_v4();
    test_full_chain_sgx_v4();
    test_header_rejections();
    test_report_body_truncation();
    test_signature_length_smuggling();
    test_nested_auth_boundaries();
    test_debug_bits();
    test_qe_report_data_binding();
    test_policy_rejections();
    test_svn_rollback();
    test_signature_callbacks();

    if (g_failures != 0) {
        std::cerr << g_failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all tests passed\n";
    return 0;
}
