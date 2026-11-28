#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "dcap/sha256.hpp"

namespace dcap {

constexpr std::size_t kQuoteHeaderSize = 48;
constexpr std::size_t kSgxReportBodySize = 384;
constexpr std::size_t kTdx10ReportBodySize = 584;
constexpr std::size_t kEcdsaSignatureSize = 64;
constexpr std::size_t kEcdsaPublicKeySize = 64;

constexpr std::uint16_t kQuoteVersion3 = 3;
constexpr std::uint16_t kQuoteVersion4 = 4;
constexpr std::uint32_t kTeeTypeSgx = 0x00000000U;
constexpr std::uint32_t kTeeTypeTdx10 = 0x00000081U;
constexpr std::uint16_t kAttKeyTypeEcdsaP256 = 2;

constexpr std::uint64_t kSgxFlagDebug = 0x0000000000000002ULL;
constexpr std::uint64_t kTdxAttributeDebug = 0x0000000000000001ULL;

inline constexpr std::array<std::uint8_t, 16> kIntelQeVendorId = {
    0x93U, 0x9aU, 0x72U, 0x33U, 0xf7U, 0x9cU, 0x4cU, 0xa9U,
    0x94U, 0x0aU, 0x0dU, 0xb3U, 0x95U, 0x7fU, 0x06U, 0x07U,
};

using Measurement32 = std::array<std::uint8_t, 32>;
using Measurement48 = std::array<std::uint8_t, 48>;
using ReportData64 = std::array<std::uint8_t, 64>;
using Signature64 = std::array<std::uint8_t, 64>;
using PublicKey64 = std::array<std::uint8_t, 64>;

struct QuoteHeader {
    std::uint16_t version = 0;
    std::uint16_t att_key_type = 0;
    std::uint32_t tee_type = 0;
    std::uint16_t qe_svn = 0;
    std::uint16_t pce_svn = 0;
    std::array<std::uint8_t, 16> qe_vendor_id{};
    std::array<std::uint8_t, 16> user_data{};
};

struct SgxAttributes {
    std::uint64_t flags = 0;
    std::uint64_t xfrm = 0;
};

struct SgxReportBody {
    std::array<std::uint8_t, 16> cpu_svn{};
    std::uint32_t misc_select = 0;
    SgxAttributes attributes{};
    Measurement32 mr_enclave{};
    Measurement32 mr_signer{};
    std::uint16_t isv_prod_id = 0;
    std::uint16_t isv_svn = 0;
    ReportData64 report_data{};
};

struct TdxReportBody {
    std::array<std::uint8_t, 16> tee_tcb_svn{};
    Measurement48 mr_seam{};
    Measurement48 mr_signer_seam{};
    std::uint64_t seam_attributes = 0;
    std::uint64_t td_attributes = 0;
    std::uint64_t xfam = 0;
    Measurement48 mr_td{};
    Measurement48 mr_config_id{};
    Measurement48 mr_owner{};
    Measurement48 mr_owner_config{};
    std::array<Measurement48, 4> rtmr{};
    ReportData64 report_data{};
};

enum class ReportBodyType {
    Sgx,
    Tdx10,
};

struct ReportBody {
    ReportBodyType type = ReportBodyType::Sgx;
    SgxReportBody sgx{};
    TdxReportBody tdx{};
};

struct EcdsaAuthData {
    Signature64 isv_enclave_report_signature{};
    PublicKey64 ecdsa_attestation_key{};
    SgxReportBody qe_report_body{};
    Signature64 qe_report_signature{};
    std::uint32_t qe_auth_data_size = 0;
    std::vector<std::uint8_t> qe_auth_data;
    std::uint16_t qe_cert_data_type = 0;
    std::uint32_t qe_cert_data_size = 0;
    std::vector<std::uint8_t> qe_cert_data;
};

struct ParsedQuote {
    QuoteHeader header{};
    ReportBody report_body{};
    EcdsaAuthData auth_data{};
    std::uint32_t signature_data_length = 0;
    std::size_t report_body_offset = kQuoteHeaderSize;
    std::size_t auth_data_offset = 0;
};

enum class ErrorCode : std::uint32_t {
    None = 0,
    NullInput,
    InputTooShort,
    UnsupportedQuoteVersion,
    UnsupportedTeeType,
    UnsupportedAttestationKeyType,
    QeVendorIdMismatch,
    TruncatedReportBody,
    MissingSignatureLength,
    SignatureLengthTruncated,
    SignatureLengthTrailingBytes,
    AuthDataTooShort,
    QeAuthDataSizeOutOfRange,
    QeCertDataLengthOutOfRange,
    QeCertDataTrailingBytes,
    DebugFlagSet,
    QeReportDebugFlagSet,
    MeasurementNotAllowed,
    ExpectedReportDataNotConfigured,
    ReportDataMismatch,
    TeeTcbSvnBelowMinimum,
    IsvSvnBelowMinimum,
    QeReportDataBindingMismatch,
    QeReportDataPaddingNonZero,
    MissingQuoteSignatureVerifier,
    MissingQeSignatureVerifier,
    QuoteSignatureRejected,
    QeSignatureRejected,
};

const char* error_code_name(ErrorCode code) noexcept;

struct Diagnostic {
    ErrorCode code = ErrorCode::None;
    std::string field;
    std::string message;
    std::size_t offset = 0;
};

struct ParseResult {
    ParsedQuote quote;
    std::vector<Diagnostic> diagnostics;

    bool ok() const noexcept { return diagnostics.empty(); }
};

struct QuotePolicy {
    std::optional<ReportData64> expected_report_data;
    std::vector<Measurement32> allowed_mr_enclave;
    std::vector<Measurement48> allowed_mr_td;

    // Each TCB SVN component must be greater than or equal to its baseline.
    std::array<std::uint8_t, 16> minimum_tee_tcb_svn{};
    std::uint16_t minimum_isv_svn = 0;
};

struct QuoteSignatureInput {
    Sha256Digest digest{};
    Signature64 signature{};              // ECDSA r || s, 32 bytes each.
    PublicKey64 attestation_public_key{}; // P-256 X || Y, 32 bytes each.
};

struct QeSignatureInput {
    Sha256Digest digest{};
    Signature64 signature{}; // ECDSA r || s, 32 bytes each.
    std::uint16_t qe_cert_data_type = 0;
    // Valid only for the duration of the callback.
    const std::uint8_t* qe_cert_data = nullptr;
    std::size_t qe_cert_data_size = 0;
};

using QuoteSignatureVerifier = std::function<bool(const QuoteSignatureInput&)>;
using QeSignatureVerifier = std::function<bool(const QeSignatureInput&)>;

struct Verifier {
    QuoteSignatureVerifier quote_signature;
    QeSignatureVerifier qe_signature;
};

struct VerificationResult {
    bool verified = false;
    ParsedQuote quote;
    Sha256Digest quote_digest{};
    Sha256Digest qe_report_digest{};
    std::vector<Diagnostic> diagnostics;

    bool ok() const noexcept { return verified; }
};

ParseResult parse_quote(const std::uint8_t* data, std::size_t size);
ParseResult parse_quote(const std::vector<std::uint8_t>& data);

VerificationResult verify_quote(
    const std::uint8_t* data,
    std::size_t size,
    const QuotePolicy& policy,
    const Verifier& verifier);

VerificationResult verify_quote(
    const std::vector<std::uint8_t>& data,
    const QuotePolicy& policy,
    const Verifier& verifier);

} // namespace dcap
