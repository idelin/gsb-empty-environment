#include "dcap/quote.hpp"

#include <algorithm>
#include <utility>

namespace dcap {
namespace {

constexpr std::size_t kIsvSignatureOffset = 0;
constexpr std::size_t kAttestationKeyOffset = 64;
constexpr std::size_t kQeReportOffset = 128;
constexpr std::size_t kQeSignatureOffset = 512;
constexpr std::size_t kQeAuthDataSizeOffset = 576;
constexpr std::size_t kQeAuthDataOffset = 580;
constexpr std::size_t kQeCertHeaderSize = 6;

constexpr std::size_t kSgxCpuSvnOffset = 0;
constexpr std::size_t kSgxMiscSelectOffset = 16;
constexpr std::size_t kSgxAttributesOffset = 48;
constexpr std::size_t kSgxMrEnclaveOffset = 64;
constexpr std::size_t kSgxMrSignerOffset = 128;
constexpr std::size_t kSgxIsvProdIdOffset = 256;
constexpr std::size_t kSgxIsvSvnOffset = 258;
constexpr std::size_t kSgxReportDataOffset = 320;

constexpr std::size_t kTdxTeeTcbSvnOffset = 0;
constexpr std::size_t kTdxMrSeamOffset = 16;
constexpr std::size_t kTdxMrSignerSeamOffset = 64;
constexpr std::size_t kTdxSeamAttributesOffset = 112;
constexpr std::size_t kTdxTdAttributesOffset = 120;
constexpr std::size_t kTdxXfamOffset = 128;
constexpr std::size_t kTdxMrTdOffset = 136;
constexpr std::size_t kTdxMrConfigIdOffset = 184;
constexpr std::size_t kTdxMrOwnerOffset = 232;
constexpr std::size_t kTdxMrOwnerConfigOffset = 280;
constexpr std::size_t kTdxRtmrOffset = 328;
constexpr std::size_t kTdxReportDataOffset = 520;

std::uint16_t read_le16(const std::uint8_t* bytes) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[0]) |
        static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(bytes[1]) << 8U));
}

std::uint32_t read_le32(const std::uint8_t* bytes) noexcept {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8U) |
           (static_cast<std::uint32_t>(bytes[2]) << 16U) |
           (static_cast<std::uint32_t>(bytes[3]) << 24U);
}

std::uint64_t read_le64(const std::uint8_t* bytes) noexcept {
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < 8U; ++index) {
        value |= static_cast<std::uint64_t>(bytes[index])
                 << (8U * static_cast<unsigned>(index));
    }
    return value;
}

template <std::size_t Size>
std::array<std::uint8_t, Size> copy_bytes(const std::uint8_t* bytes) noexcept {
    std::array<std::uint8_t, Size> result{};
    for (std::size_t index = 0; index < Size; ++index) {
        result[index] = bytes[index];
    }
    return result;
}

void add_error(
    std::vector<Diagnostic>& diagnostics,
    ErrorCode code,
    const char* field,
    const char* message,
    std::size_t offset) {
    diagnostics.push_back(Diagnostic{code, field, message, offset});
}

SgxReportBody parse_sgx_report_body(const std::uint8_t* bytes) noexcept {
    SgxReportBody body{};
    body.cpu_svn = copy_bytes<16>(bytes + kSgxCpuSvnOffset);
    body.misc_select = read_le32(bytes + kSgxMiscSelectOffset);
    body.attributes.flags = read_le64(bytes + kSgxAttributesOffset);
    body.attributes.xfrm = read_le64(bytes + kSgxAttributesOffset + 8U);
    body.mr_enclave = copy_bytes<32>(bytes + kSgxMrEnclaveOffset);
    body.mr_signer = copy_bytes<32>(bytes + kSgxMrSignerOffset);
    body.isv_prod_id = read_le16(bytes + kSgxIsvProdIdOffset);
    body.isv_svn = read_le16(bytes + kSgxIsvSvnOffset);
    body.report_data = copy_bytes<64>(bytes + kSgxReportDataOffset);
    return body;
}

TdxReportBody parse_tdx_report_body(const std::uint8_t* bytes) noexcept {
    TdxReportBody body{};
    body.tee_tcb_svn = copy_bytes<16>(bytes + kTdxTeeTcbSvnOffset);
    body.mr_seam = copy_bytes<48>(bytes + kTdxMrSeamOffset);
    body.mr_signer_seam = copy_bytes<48>(bytes + kTdxMrSignerSeamOffset);
    body.seam_attributes = read_le64(bytes + kTdxSeamAttributesOffset);
    body.td_attributes = read_le64(bytes + kTdxTdAttributesOffset);
    body.xfam = read_le64(bytes + kTdxXfamOffset);
    body.mr_td = copy_bytes<48>(bytes + kTdxMrTdOffset);
    body.mr_config_id = copy_bytes<48>(bytes + kTdxMrConfigIdOffset);
    body.mr_owner = copy_bytes<48>(bytes + kTdxMrOwnerOffset);
    body.mr_owner_config = copy_bytes<48>(bytes + kTdxMrOwnerConfigOffset);
    for (std::size_t index = 0; index < body.rtmr.size(); ++index) {
        body.rtmr[index] =
            copy_bytes<48>(bytes + kTdxRtmrOffset + (index * 48U));
    }
    body.report_data = copy_bytes<64>(bytes + kTdxReportDataOffset);
    return body;
}

bool is_allowed(
    const std::vector<Measurement32>& allowed,
    const Measurement32& value) noexcept {
    return std::any_of(
        allowed.begin(),
        allowed.end(),
        [&value](const Measurement32& candidate) { return candidate == value; });
}

bool is_allowed(
    const std::vector<Measurement48>& allowed,
    const Measurement48& value) noexcept {
    return std::any_of(
        allowed.begin(),
        allowed.end(),
        [&value](const Measurement48& candidate) { return candidate == value; });
}

bool is_zero(const std::uint8_t* data, std::size_t size) noexcept {
    return std::all_of(data, data + size, [](std::uint8_t byte) {
        return byte == 0U;
    });
}

bool tdx_svn_below_minimum(
    const std::array<std::uint8_t, 16>& actual,
    const std::array<std::uint8_t, 16>& minimum) noexcept {
    for (std::size_t index = 0; index < actual.size(); ++index) {
        if (actual[index] < minimum[index]) {
            return true;
        }
    }
    return false;
}

} // namespace

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::None:
        return "None";
    case ErrorCode::NullInput:
        return "NullInput";
    case ErrorCode::InputTooShort:
        return "InputTooShort";
    case ErrorCode::UnsupportedQuoteVersion:
        return "UnsupportedQuoteVersion";
    case ErrorCode::UnsupportedTeeType:
        return "UnsupportedTeeType";
    case ErrorCode::UnsupportedAttestationKeyType:
        return "UnsupportedAttestationKeyType";
    case ErrorCode::QeVendorIdMismatch:
        return "QeVendorIdMismatch";
    case ErrorCode::TruncatedReportBody:
        return "TruncatedReportBody";
    case ErrorCode::MissingSignatureLength:
        return "MissingSignatureLength";
    case ErrorCode::SignatureLengthTruncated:
        return "SignatureLengthTruncated";
    case ErrorCode::SignatureLengthTrailingBytes:
        return "SignatureLengthTrailingBytes";
    case ErrorCode::AuthDataTooShort:
        return "AuthDataTooShort";
    case ErrorCode::QeAuthDataSizeOutOfRange:
        return "QeAuthDataSizeOutOfRange";
    case ErrorCode::QeCertDataLengthOutOfRange:
        return "QeCertDataLengthOutOfRange";
    case ErrorCode::QeCertDataTrailingBytes:
        return "QeCertDataTrailingBytes";
    case ErrorCode::DebugFlagSet:
        return "DebugFlagSet";
    case ErrorCode::QeReportDebugFlagSet:
        return "QeReportDebugFlagSet";
    case ErrorCode::MeasurementNotAllowed:
        return "MeasurementNotAllowed";
    case ErrorCode::ExpectedReportDataNotConfigured:
        return "ExpectedReportDataNotConfigured";
    case ErrorCode::ReportDataMismatch:
        return "ReportDataMismatch";
    case ErrorCode::TeeTcbSvnBelowMinimum:
        return "TeeTcbSvnBelowMinimum";
    case ErrorCode::IsvSvnBelowMinimum:
        return "IsvSvnBelowMinimum";
    case ErrorCode::QeReportDataBindingMismatch:
        return "QeReportDataBindingMismatch";
    case ErrorCode::QeReportDataPaddingNonZero:
        return "QeReportDataPaddingNonZero";
    case ErrorCode::MissingQuoteSignatureVerifier:
        return "MissingQuoteSignatureVerifier";
    case ErrorCode::MissingQeSignatureVerifier:
        return "MissingQeSignatureVerifier";
    case ErrorCode::QuoteSignatureRejected:
        return "QuoteSignatureRejected";
    case ErrorCode::QeSignatureRejected:
        return "QeSignatureRejected";
    }
    return "Unknown";
}

ParseResult parse_quote(const std::uint8_t* data, std::size_t size) {
    ParseResult result;

    if (data == nullptr) {
        add_error(
            result.diagnostics,
            ErrorCode::NullInput,
            "quote",
            "quote data pointer is null",
            0);
        return result;
    }
    if (size < kQuoteHeaderSize) {
        add_error(
            result.diagnostics,
            ErrorCode::InputTooShort,
            "header",
            "quote is shorter than the 48-byte header",
            size);
        return result;
    }

    QuoteHeader& header = result.quote.header;
    header.version = read_le16(data);
    header.att_key_type = read_le16(data + 2U);
    header.tee_type = read_le32(data + 4U);
    header.qe_svn = read_le16(data + 8U);
    header.pce_svn = read_le16(data + 10U);
    header.qe_vendor_id = copy_bytes<16>(data + 12U);
    header.user_data = copy_bytes<16>(data + 28U);

    if (header.version != kQuoteVersion3 &&
        header.version != kQuoteVersion4) {
        add_error(
            result.diagnostics,
            ErrorCode::UnsupportedQuoteVersion,
            "header.version",
            "only quote versions 3 and 4 are supported",
            0);
        return result;
    }

    if (header.version == kQuoteVersion3) {
        if (header.tee_type != kTeeTypeSgx) {
            add_error(
                result.diagnostics,
                ErrorCode::UnsupportedTeeType,
                "header.tee_type",
                "quote version 3 only permits tee_type 0x00000000 (SGX)",
                4);
            return result;
        }
    } else if (
        header.tee_type != kTeeTypeSgx &&
        header.tee_type != kTeeTypeTdx10) {
        add_error(
            result.diagnostics,
            ErrorCode::UnsupportedTeeType,
            "header.tee_type",
            "quote version 4 only permits tee_type 0x00000000 (SGX) "
            "or 0x00000081 (TDX 1.0)",
            4);
        return result;
    }

    if (header.att_key_type != kAttKeyTypeEcdsaP256) {
        add_error(
            result.diagnostics,
            ErrorCode::UnsupportedAttestationKeyType,
            "header.att_key_type",
            "attestation key type must be 2 (ECDSA-256-with-P-256)",
            2);
        return result;
    }

    if (header.qe_vendor_id != kIntelQeVendorId) {
        add_error(
            result.diagnostics,
            ErrorCode::QeVendorIdMismatch,
            "header.qe_vendor_id",
            "QE vendor ID does not match the Intel GUID",
            12);
        return result;
    }

    const bool is_tdx = header.tee_type == kTeeTypeTdx10;
    const std::size_t report_body_size =
        is_tdx ? kTdx10ReportBodySize : kSgxReportBodySize;
    const std::size_t report_end = kQuoteHeaderSize + report_body_size;

    if (size < report_end) {
        add_error(
            result.diagnostics,
            ErrorCode::TruncatedReportBody,
            "report_body",
            is_tdx ? "TDX 1.0 report body requires 584 bytes"
                   : "SGX report body requires 384 bytes",
            kQuoteHeaderSize);
        return result;
    }

    result.quote.report_body.type =
        is_tdx ? ReportBodyType::Tdx10 : ReportBodyType::Sgx;
    if (is_tdx) {
        result.quote.report_body.tdx =
            parse_tdx_report_body(data + kQuoteHeaderSize);
    } else {
        result.quote.report_body.sgx =
            parse_sgx_report_body(data + kQuoteHeaderSize);
    }

    if (size < report_end + 4U) {
        add_error(
            result.diagnostics,
            ErrorCode::MissingSignatureLength,
            "signature_data_len",
            "quote does not contain the 4-byte signature_data_len",
            report_end);
        return result;
    }

    const std::size_t auth_offset = report_end + 4U;
    const std::uint32_t signature_data_length = read_le32(data + report_end);
    result.quote.signature_data_length = signature_data_length;
    result.quote.report_body_offset = kQuoteHeaderSize;
    result.quote.auth_data_offset = auth_offset;

    const std::size_t available_auth_bytes = size - auth_offset;
    const std::size_t claimed_auth_bytes =
        static_cast<std::size_t>(signature_data_length);
    if (claimed_auth_bytes > available_auth_bytes) {
        add_error(
            result.diagnostics,
            ErrorCode::SignatureLengthTruncated,
            "signature_data_len",
            "signature_data_len extends beyond the end of the quote",
            report_end);
        return result;
    }
    if (claimed_auth_bytes < available_auth_bytes) {
        add_error(
            result.diagnostics,
            ErrorCode::SignatureLengthTrailingBytes,
            "signature_data_len",
            "bytes remain after signature_data_len; quote must end exactly",
            report_end);
        return result;
    }

    if (claimed_auth_bytes < kQeAuthDataOffset + kQeCertHeaderSize) {
        add_error(
            result.diagnostics,
            ErrorCode::AuthDataTooShort,
            "auth_data",
            "ECDSA AuthData is shorter than its fixed fields",
            auth_offset);
        return result;
    }

    const std::uint8_t* auth = data + auth_offset;
    EcdsaAuthData& parsed_auth = result.quote.auth_data;
    parsed_auth.isv_enclave_report_signature =
        copy_bytes<64>(auth + kIsvSignatureOffset);
    parsed_auth.ecdsa_attestation_key =
        copy_bytes<64>(auth + kAttestationKeyOffset);
    parsed_auth.qe_report_body =
        parse_sgx_report_body(auth + kQeReportOffset);
    parsed_auth.qe_report_signature =
        copy_bytes<64>(auth + kQeSignatureOffset);

    const std::uint32_t qe_auth_data_size =
        read_le32(auth + kQeAuthDataSizeOffset);
    parsed_auth.qe_auth_data_size = qe_auth_data_size;
    const std::size_t qe_auth_data_size_wide =
        static_cast<std::size_t>(qe_auth_data_size);
    const std::size_t bytes_after_auth_size =
        claimed_auth_bytes - kQeAuthDataOffset;
    if (qe_auth_data_size_wide >
        bytes_after_auth_size - kQeCertHeaderSize) {
        add_error(
            result.diagnostics,
            ErrorCode::QeAuthDataSizeOutOfRange,
            "auth_data.qe_auth_data_size",
            "qe_auth_data_size exceeds the remaining AuthData",
            auth_offset + kQeAuthDataSizeOffset);
        return result;
    }

    const std::size_t cert_header_offset =
        kQeAuthDataOffset + qe_auth_data_size_wide;
    parsed_auth.qe_auth_data.assign(
        auth + kQeAuthDataOffset,
        auth + cert_header_offset);

    parsed_auth.qe_cert_data_type =
        read_le16(auth + cert_header_offset);
    parsed_auth.qe_cert_data_size =
        read_le32(auth + cert_header_offset + 2U);

    const std::size_t cert_data_offset =
        cert_header_offset + kQeCertHeaderSize;
    const std::size_t cert_data_size_wide =
        static_cast<std::size_t>(parsed_auth.qe_cert_data_size);
    const std::size_t remaining_after_cert_header =
        claimed_auth_bytes - cert_data_offset;

    if (cert_data_size_wide > remaining_after_cert_header) {
        add_error(
            result.diagnostics,
            ErrorCode::QeCertDataLengthOutOfRange,
            "auth_data.qe_cert_data_size",
            "qe_cert_data_size exceeds the end of AuthData",
            auth_offset + cert_header_offset + 2U);
        return result;
    }
    if (cert_data_size_wide < remaining_after_cert_header) {
        add_error(
            result.diagnostics,
            ErrorCode::QeCertDataTrailingBytes,
            "auth_data.qe_cert_data",
            "bytes remain after qe_cert_data; AuthData must end exactly",
            auth_offset + cert_data_offset + cert_data_size_wide);
        return result;
    }

    parsed_auth.qe_cert_data.assign(
        auth + cert_data_offset,
        auth + cert_data_offset + cert_data_size_wide);

    return result;
}

ParseResult parse_quote(const std::vector<std::uint8_t>& data) {
    return parse_quote(data.data(), data.size());
}

VerificationResult verify_quote(
    const std::uint8_t* data,
    std::size_t size,
    const QuotePolicy& policy,
    const Verifier& verifier) {
    VerificationResult result;
    ParseResult parsed = parse_quote(data, size);
    result.quote = std::move(parsed.quote);
    result.diagnostics = std::move(parsed.diagnostics);
    if (!result.diagnostics.empty()) {
        return result;
    }

    const std::size_t report_body_size =
        result.quote.report_body.type == ReportBodyType::Tdx10
            ? kTdx10ReportBodySize
            : kSgxReportBodySize;
    result.quote_digest = Sha256::hash(data, kQuoteHeaderSize + report_body_size);
    result.qe_report_digest = Sha256::hash(
        data + result.quote.auth_data_offset + kQeReportOffset,
        kSgxReportBodySize);

    if (result.quote.report_body.type == ReportBodyType::Sgx) {
        const SgxReportBody& body = result.quote.report_body.sgx;
        if ((body.attributes.flags & kSgxFlagDebug) != 0U) {
            add_error(
                result.diagnostics,
                ErrorCode::DebugFlagSet,
                "report_body.attributes.flags",
                "SGX DEBUG attribute is set",
                kQuoteHeaderSize + kSgxAttributesOffset);
        }
        if (!is_allowed(policy.allowed_mr_enclave, body.mr_enclave)) {
            add_error(
                result.diagnostics,
                ErrorCode::MeasurementNotAllowed,
                "report_body.mr_enclave",
                "mr_enclave is not present in the policy whitelist",
                kQuoteHeaderSize + kSgxMrEnclaveOffset);
        }
        if (body.isv_svn < policy.minimum_isv_svn) {
            add_error(
                result.diagnostics,
                ErrorCode::IsvSvnBelowMinimum,
                "report_body.isv_svn",
                "isv_svn is below the anti-rollback baseline",
                kQuoteHeaderSize + kSgxIsvSvnOffset);
        }
    } else {
        const TdxReportBody& body = result.quote.report_body.tdx;
        if ((body.td_attributes & kTdxAttributeDebug) != 0U) {
            add_error(
                result.diagnostics,
                ErrorCode::DebugFlagSet,
                "report_body.td_attributes",
                "TDX DEBUG attribute is set",
                kQuoteHeaderSize + kTdxTdAttributesOffset);
        }
        if (!is_allowed(policy.allowed_mr_td, body.mr_td)) {
            add_error(
                result.diagnostics,
                ErrorCode::MeasurementNotAllowed,
                "report_body.mr_td",
                "mr_td is not present in the policy whitelist",
                kQuoteHeaderSize + kTdxMrTdOffset);
        }
        if (tdx_svn_below_minimum(
                body.tee_tcb_svn,
                policy.minimum_tee_tcb_svn)) {
            add_error(
                result.diagnostics,
                ErrorCode::TeeTcbSvnBelowMinimum,
                "report_body.tee_tcb_svn",
                "a tee_tcb_svn component is below the anti-rollback baseline",
                kQuoteHeaderSize + kTdxTeeTcbSvnOffset);
        }
    }

    if ((result.quote.auth_data.qe_report_body.attributes.flags &
         kSgxFlagDebug) != 0U) {
        add_error(
            result.diagnostics,
            ErrorCode::QeReportDebugFlagSet,
            "auth_data.qe_report_body.attributes.flags",
            "QE report DEBUG attribute is set",
            result.quote.auth_data_offset + kQeReportOffset +
                kSgxAttributesOffset);
    }

    if (!policy.expected_report_data.has_value()) {
        add_error(
            result.diagnostics,
            ErrorCode::ExpectedReportDataNotConfigured,
            "policy.expected_report_data",
            "policy must provide the expected 64-byte report_data",
            0);
    } else {
        const ReportData64& actual_report_data =
            result.quote.report_body.type == ReportBodyType::Sgx
                ? result.quote.report_body.sgx.report_data
                : result.quote.report_body.tdx.report_data;
        const std::size_t report_data_offset =
            result.quote.report_body.type == ReportBodyType::Sgx
                ? kQuoteHeaderSize + kSgxReportDataOffset
                : kQuoteHeaderSize + kTdxReportDataOffset;
        if (actual_report_data != *policy.expected_report_data) {
            add_error(
                result.diagnostics,
                ErrorCode::ReportDataMismatch,
                "report_body.report_data",
                "report_data does not match the expected nonce/public-key hash",
                report_data_offset);
        }
    }

    Sha256 binding_hash;
    binding_hash.update(
        result.quote.auth_data.ecdsa_attestation_key.data(),
        result.quote.auth_data.ecdsa_attestation_key.size());
    binding_hash.update(
        result.quote.auth_data.qe_auth_data.data(),
        result.quote.auth_data.qe_auth_data.size());
    const Sha256Digest binding = binding_hash.finalize();

    const ReportData64& qe_report_data =
        result.quote.auth_data.qe_report_body.report_data;
    bool binding_matches = true;
    for (std::size_t index = 0; index < 32U; ++index) {
        if (binding[index] != qe_report_data[index]) {
            binding_matches = false;
            break;
        }
    }
    if (!binding_matches) {
        add_error(
            result.diagnostics,
            ErrorCode::QeReportDataBindingMismatch,
            "auth_data.qe_report_body.report_data[0:32]",
            "QE report_data does not equal "
            "SHA-256(ecdsa_attestation_key || qe_auth_data)",
            result.quote.auth_data_offset + kQeReportOffset +
                kSgxReportDataOffset);
    }
    if (!is_zero(qe_report_data.data() + 32U, 32U)) {
        add_error(
            result.diagnostics,
            ErrorCode::QeReportDataPaddingNonZero,
            "auth_data.qe_report_body.report_data[32:64]",
            "upper 32 bytes of QE report_data must be zero",
            result.quote.auth_data_offset + kQeReportOffset +
                kSgxReportDataOffset + 32U);
    }

    if (!result.diagnostics.empty()) {
        return result;
    }

    if (!verifier.quote_signature) {
        add_error(
            result.diagnostics,
            ErrorCode::MissingQuoteSignatureVerifier,
            "verifier.quote_signature",
            "no quote signature verifier callback was provided",
            0);
    }
    if (!verifier.qe_signature) {
        add_error(
            result.diagnostics,
            ErrorCode::MissingQeSignatureVerifier,
            "verifier.qe_signature",
            "no QE signature verifier callback was provided",
            0);
    }

    if (verifier.quote_signature) {
        QuoteSignatureInput input;
        input.digest = result.quote_digest;
        input.signature = result.quote.auth_data.isv_enclave_report_signature;
        input.attestation_public_key =
            result.quote.auth_data.ecdsa_attestation_key;
        if (!verifier.quote_signature(input)) {
            add_error(
                result.diagnostics,
                ErrorCode::QuoteSignatureRejected,
                "auth_data.isv_enclave_report_signature",
                "quote signature verification callback rejected the signature",
                result.quote.auth_data_offset + kIsvSignatureOffset);
        }
    }

    if (verifier.qe_signature) {
        QeSignatureInput input;
        input.digest = result.qe_report_digest;
        input.signature = result.quote.auth_data.qe_report_signature;
        input.qe_cert_data_type = result.quote.auth_data.qe_cert_data_type;
        input.qe_cert_data = result.quote.auth_data.qe_cert_data.data();
        input.qe_cert_data_size =
            result.quote.auth_data.qe_cert_data.size();
        if (!verifier.qe_signature(input)) {
            add_error(
                result.diagnostics,
                ErrorCode::QeSignatureRejected,
                "auth_data.qe_report_signature",
                "QE report signature verification callback rejected "
                "the signature",
                result.quote.auth_data_offset + kQeSignatureOffset);
        }
    }

    result.verified = result.diagnostics.empty();
    return result;
}

VerificationResult verify_quote(
    const std::vector<std::uint8_t>& data,
    const QuotePolicy& policy,
    const Verifier& verifier) {
    return verify_quote(data.data(), data.size(), policy, verifier);
}

} // namespace dcap
