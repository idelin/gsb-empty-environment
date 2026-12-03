#include "emv/oda.hpp"

#include <algorithm>

namespace emv {
namespace {

constexpr std::uint8_t kRecoveredHeader = 0x6A;
constexpr std::uint8_t kRecoveredTrailer = 0xBC;
constexpr std::uint8_t kSdadFormat = 0x05;
constexpr std::uint8_t kSsadFormat = 0x03;
constexpr std::uint8_t kBrowserPadding = 0xBB;

Result<Bytes> find_unique_across(
    const std::vector<const std::vector<Tlv>*>& scopes, const Bytes& tag) {
    std::vector<const Tlv*> matches;
    for (const auto* scope : scopes) {
        auto found = find_tags(*scope, tag);
        matches.insert(matches.end(), found.begin(), found.end());
    }
    if (matches.empty()) {
        return Result<Bytes>::failure(
            ErrorCode::MissingTag, "required tag is absent: " + hex(tag));
    }
    if (matches.size() != 1) {
        return Result<Bytes>::failure(
            ErrorCode::AmbiguousTag,
            "tag occurs more than once across card data: " + hex(tag));
    }
    return Result<Bytes>::success(matches.front()->value);
}

Result<Bytes> find_unique_or(
    const std::vector<const std::vector<Tlv>*>& scopes, const Bytes& tag,
    ErrorCode missing_code, const std::string& missing_message) {
    auto result = find_unique_across(scopes, tag);
    if (!result.ok() && result.status.code == ErrorCode::MissingTag) {
        return Result<Bytes>::failure(missing_code, missing_message);
    }
    return result;
}

Result<Bytes> find_optional_across(
    const std::vector<const std::vector<Tlv>*>& scopes, const Bytes& tag) {
    auto result = find_unique_across(scopes, tag);
    if (!result.ok() && result.status.code == ErrorCode::MissingTag) {
        return Result<Bytes>::success(Bytes{});
    }
    return result;
}

bool all_browser_padding(const Bytes& value, std::size_t begin,
                         std::size_t end) {
    if (begin > end || end > value.size()) {
        return false;
    }
    return std::all_of(value.begin() + static_cast<std::ptrdiff_t>(begin),
                       value.begin() + static_cast<std::ptrdiff_t>(end),
                       [](std::uint8_t byte) {
                           return byte == kBrowserPadding;
                       });
}

Result<Status> check_method_policy(const Aip& aip, const OdaPolicy& policy) {
    switch (policy.method) {
        case OdaMethod::Cda:
            if (!policy.terminal_supports_cda) {
                return Result<Status>::failure(
                    ErrorCode::UnsupportedOdaMethod,
                    "terminal policy disables CDA");
            }
            if (!aip.cda) {
                return Result<Status>::failure(
                    ErrorCode::OdaMethodMismatch,
                    "CDA requested but AIP does not advertise CDA");
            }
            break;

        case OdaMethod::Dda:
            if (!policy.terminal_supports_dda) {
                return Result<Status>::failure(
                    ErrorCode::UnsupportedOdaMethod,
                    "terminal policy disables DDA");
            }
            if (aip.cda && policy.terminal_supports_cda) {
                return Result<Status>::failure(
                    ErrorCode::OdaDowngrade,
                    "card and terminal support CDA; DDA downgrade rejected");
            }
            if (!aip.dda && !aip.cda) {
                return Result<Status>::failure(
                    ErrorCode::OdaMethodMismatch,
                    "DDA requested but AIP does not advertise DDA or CDA");
            }
            break;

        case OdaMethod::Sda:
            if (!policy.terminal_supports_sda) {
                return Result<Status>::failure(
                    ErrorCode::UnsupportedOdaMethod,
                    "terminal policy disables SDA");
            }
            if (aip.cda || aip.dda) {
                return Result<Status>::failure(
                    ErrorCode::OdaDowngrade,
                    "card supports CDA or DDA; SDA downgrade rejected");
            }
            if (!aip.sda) {
                return Result<Status>::failure(
                    ErrorCode::OdaMethodMismatch,
                    "SDA requested but AIP does not advertise SDA");
            }
            break;
    }
    return Result<Status>::success(Status::success());
}

Result<Status> verify_sda_ssad(const RsaPublicKey& issuer_key,
                               const Bytes& ssad, const Bytes& static_data,
                               const RsaRecoverFunction& recover,
                               const HashFunction& hash) {
    auto recovered = invoke_recovery(recover, issuer_key, ssad);
    if (!recovered.ok()) {
        return Result<Status>::failure(recovered.status.code,
                                       recovered.status.message);
    }
    const Bytes& data = recovered.value;
    if (data.size() < 5 + 21) {
        return Result<Status>::failure(
            ErrorCode::MalformedSdad, "SSAD recovered data is too short");
    }
    if (data[0] != kRecoveredHeader || data[1] != kSsadFormat ||
        data.back() != kRecoveredTrailer) {
        return Result<Status>::failure(
            ErrorCode::InvalidCertificate,
            "SSAD header, format or trailer is invalid");
    }

    HashAlgorithm algorithm;
    switch (data[2]) {
        case 0x01:
            algorithm = HashAlgorithm::Sha1;
            break;
        case 0x02:
            algorithm = HashAlgorithm::Sha256;
            break;
        default:
            return Result<Status>::failure(
                ErrorCode::InvalidCertificate,
                "SSAD hash algorithm is unsupported");
    }

    const std::size_t digest_length = hash_length(algorithm);
    if (data.size() < 5 + digest_length + 1) {
        return Result<Status>::failure(
            ErrorCode::MalformedSdad, "SSAD hash field is truncated");
    }
    const std::size_t hash_start = data.size() - digest_length - 1;
    if (!all_browser_padding(data, 5, hash_start)) {
        return Result<Status>::failure(
            ErrorCode::MalformedSdad, "SSAD padding is not 0xBB");
    }

    Bytes hash_input(data.begin() + 1,
                     data.begin() + static_cast<std::ptrdiff_t>(hash_start));
    hash_input.insert(hash_input.end(), static_data.begin(),
                      static_data.end());

    auto digest = invoke_hash(hash, algorithm, hash_input);
    if (!digest.ok()) {
        return Result<Status>::failure(digest.status.code,
                                       digest.status.message);
    }
    const Bytes recovered_digest(
        data.begin() + static_cast<std::ptrdiff_t>(hash_start),
        data.begin() + static_cast<std::ptrdiff_t>(hash_start + digest_length));
    if (!constant_time_equal(digest.value, recovered_digest)) {
        return Result<Status>::failure(
            ErrorCode::SdadHashMismatch,
            "SSAD static data hash mismatch");
    }
    return Result<Status>::success(Status::success());
}

Result<Status> verify_dda_sdad(const RsaPublicKey& icc_key,
                               const Bytes& sdad, const Bytes& terminal_un,
                               const RsaRecoverFunction& recover,
                               const HashFunction& hash) {
    auto recovered = invoke_recovery(recover, icc_key, sdad);
    if (!recovered.ok()) {
        return Result<Status>::failure(recovered.status.code,
                                       recovered.status.message);
    }
    const Bytes& data = recovered.value;
    if (data.size() < 4 + 1 + 1) {
        return Result<Status>::failure(
            ErrorCode::MalformedSdad, "SDAD recovered data is too short");
    }
    if (data[0] != kRecoveredHeader || data[1] != kSdadFormat ||
        data.back() != kRecoveredTrailer) {
        return Result<Status>::failure(
            ErrorCode::MalformedSdad,
            "DDA SDAD header, format or trailer is invalid");
    }

    HashAlgorithm algorithm;
    switch (data[2]) {
        case 0x01:
            algorithm = HashAlgorithm::Sha1;
            break;
        case 0x02:
            algorithm = HashAlgorithm::Sha256;
            break;
        default:
            return Result<Status>::failure(
                ErrorCode::MalformedSdad,
                "DDA SDAD hash algorithm is unsupported");
    }
    const std::size_t digest_length = hash_length(algorithm);
    const std::size_t dynamic_length = data[3];
    if (dynamic_length == 0 ||
        data.size() < 4 + dynamic_length + digest_length + 1) {
        return Result<Status>::failure(
            ErrorCode::MalformedSdad,
            "DDA SDAD dynamic data length is invalid");
    }

    const std::size_t dynamic_end = 4 + dynamic_length;
    const std::size_t hash_start = data.size() - digest_length - 1;
    if (hash_start < dynamic_end ||
        !all_browser_padding(data, dynamic_end, hash_start)) {
        return Result<Status>::failure(
            ErrorCode::MalformedSdad,
            "DDA SDAD padding is invalid");
    }
    if (terminal_un.size() != 4) {
        return Result<Status>::failure(
            ErrorCode::UnpredictableNumberMissing,
            "DDA SDAD requires a four-byte terminal UN");
    }

    Bytes hash_input(data.begin() + 1,
                     data.begin() + static_cast<std::ptrdiff_t>(hash_start));
    hash_input.insert(hash_input.end(), terminal_un.begin(),
                      terminal_un.end());

    auto digest = invoke_hash(hash, algorithm, hash_input);
    if (!digest.ok()) {
        return Result<Status>::failure(digest.status.code,
                                       digest.status.message);
    }
    const Bytes recovered_digest(
        data.begin() + static_cast<std::ptrdiff_t>(hash_start),
        data.begin() + static_cast<std::ptrdiff_t>(hash_start + digest_length));
    if (!constant_time_equal(digest.value, recovered_digest)) {
        return Result<Status>::failure(
            ErrorCode::SdadHashMismatch, "DDA SDAD hash mismatch");
    }
    return Result<Status>::success(Status::success());
}

class ReservationGuard {
public:
    ReservationGuard(UnpredictableNumberStore& store, Bytes value)
        : store_(store), value_(std::move(value)) {}

    ~ReservationGuard() {
        if (active_) {
            store_.rollback(value_);
        }
    }

    void release() noexcept { active_ = false; }

private:
    UnpredictableNumberStore& store_;
    Bytes value_;
    bool active_ = true;
};

}  // namespace

Result<Aip> parse_aip(const Bytes& value) {
    if (value.size() != 2) {
        return Result<Aip>::failure(
            ErrorCode::AipUnavailable, "AIP must be exactly two bytes");
    }
    Aip aip;
    aip.raw = value;
    aip.sda = (value[0] & 0x40) != 0;
    aip.dda = (value[0] & 0x20) != 0;
    aip.cda = (value[0] & 0x01) != 0;
    return Result<Aip>::success(std::move(aip));
}

Result<Bytes> build_cda_transaction_hash_input(
    const Bytes& pdol_data, const Bytes& cdol_data, const Bytes& cdol2_data,
    const Bytes& generate_ac_tlvs) {
    auto roots = parse_ber_tlv(generate_ac_tlvs);
    if (!roots.ok()) {
        return Result<Bytes>::failure(roots.status.code,
                                      roots.status.message);
    }

    Bytes result;
    result.insert(result.end(), pdol_data.begin(), pdol_data.end());
    result.insert(result.end(), cdol_data.begin(), cdol_data.end());
    result.insert(result.end(), cdol2_data.begin(), cdol2_data.end());

    const std::vector<Bytes> tdhc_tags = {
        Bytes{0x9F, 0x27}, Bytes{0x9F, 0x36}, Bytes{0x9F, 0x10}};
    for (const Bytes& tag : tdhc_tags) {
        auto value = find_unique_tag(roots.value, tag);
        if (!value.ok()) {
            return Result<Bytes>::failure(value.status.code,
                                          value.status.message);
        }
        const Bytes encoded = encode_tlv(tag, value.value);
        result.insert(result.end(), encoded.begin(), encoded.end());
    }

    return Result<Bytes>::success(std::move(result));
}

Result<SdadResult> verify_cda_sdad(
    const RsaPublicKey& icc_key, const Bytes& sdad, const Bytes& expected_cid,
    const Bytes& expected_application_cryptogram, const Bytes& terminal_un,
    const Bytes& transaction_hash_input, const RsaRecoverFunction& recover,
    const HashFunction& hash) {
    if (expected_cid.size() != 1 || expected_application_cryptogram.size() != 8) {
        return Result<SdadResult>::failure(
            ErrorCode::SdadFieldMismatch,
            "CDA requires one-byte CID and eight-byte application cryptogram");
    }
    if (terminal_un.size() != 4) {
        return Result<SdadResult>::failure(
            ErrorCode::UnpredictableNumberMissing,
            "CDA requires a four-byte terminal UN");
    }

    auto recovered = invoke_recovery(recover, icc_key, sdad);
    if (!recovered.ok()) {
        return Result<SdadResult>::failure(recovered.status.code,
                                           recovered.status.message);
    }
    const Bytes& data = recovered.value;
    if (data.size() < 4 + 25 + 1) {
        return Result<SdadResult>::failure(
            ErrorCode::MalformedSdad, "CDA SDAD recovered data is too short");
    }
    if (data[0] != kRecoveredHeader || data[1] != kSdadFormat ||
        data.back() != kRecoveredTrailer) {
        return Result<SdadResult>::failure(
            ErrorCode::MalformedSdad,
            "CDA SDAD header, format or trailer is invalid");
    }

    HashAlgorithm algorithm;
    switch (data[2]) {
        case 0x01:
            algorithm = HashAlgorithm::Sha1;
            break;
        case 0x02:
            algorithm = HashAlgorithm::Sha256;
            break;
        default:
            return Result<SdadResult>::failure(
                ErrorCode::MalformedSdad,
                "CDA SDAD hash algorithm is unsupported");
    }
    const std::size_t digest_length = hash_length(algorithm);
    const std::size_t dynamic_length = data[3];
    if (data.size() < 4 + dynamic_length + digest_length + 1) {
        return Result<SdadResult>::failure(
            ErrorCode::MalformedSdad,
            "CDA SDAD dynamic data length exceeds the recovered message");
    }

    const Bytes dynamic_data(
        data.begin() + 4,
        data.begin() + static_cast<std::ptrdiff_t>(4 + dynamic_length));
    if (dynamic_data.empty()) {
        return Result<SdadResult>::failure(
            ErrorCode::MalformedSdad, "CDA SDAD dynamic data is empty");
    }
    const std::size_t dynamic_number_length = dynamic_data[0];
    if (dynamic_number_length == 0 || dynamic_number_length > 8 ||
        dynamic_data.size() < 1 + dynamic_number_length + 1 + 8 +
                                  digest_length) {
        return Result<SdadResult>::failure(
            ErrorCode::MalformedSdad,
            "CDA SDAD ICC dynamic number or cryptogram fields are truncated");
    }
    const std::size_t expected_dynamic_length =
        1 + dynamic_number_length + 1 + 8 + digest_length;
    if (dynamic_data.size() != expected_dynamic_length) {
        return Result<SdadResult>::failure(
            ErrorCode::MalformedSdad,
            "CDA SDAD dynamic data has unexpected trailing fields");
    }

    const std::size_t dynamic_end = 4 + dynamic_length;
    const std::size_t hash_start = data.size() - digest_length - 1;
    if (hash_start < dynamic_end ||
        !all_browser_padding(data, dynamic_end, hash_start)) {
        return Result<SdadResult>::failure(
            ErrorCode::MalformedSdad, "CDA SDAD padding is not 0xBB");
    }

    Bytes hash_input(data.begin() + 1,
                     data.begin() + static_cast<std::ptrdiff_t>(hash_start));
    hash_input.insert(hash_input.end(), terminal_un.begin(),
                      terminal_un.end());

    auto digest = invoke_hash(hash, algorithm, hash_input);
    if (!digest.ok()) {
        return Result<SdadResult>::failure(digest.status.code,
                                           digest.status.message);
    }
    const Bytes recovered_digest(
        data.begin() + static_cast<std::ptrdiff_t>(hash_start),
        data.begin() + static_cast<std::ptrdiff_t>(hash_start + digest_length));
    if (!constant_time_equal(digest.value, recovered_digest)) {
        return Result<SdadResult>::failure(
            ErrorCode::SdadHashMismatch, "CDA SDAD hash mismatch");
    }

    std::size_t offset = 1 + dynamic_number_length;
    SdadResult result;
    result.icc_dynamic_number = Bytes(
        dynamic_data.begin() + 1,
        dynamic_data.begin() + static_cast<std::ptrdiff_t>(offset));
    result.cid = Bytes{dynamic_data[offset++]};
    result.application_cryptogram = Bytes(
        dynamic_data.begin() + static_cast<std::ptrdiff_t>(offset),
        dynamic_data.begin() + static_cast<std::ptrdiff_t>(offset + 8));
    offset += 8;
    result.transaction_data_hash_code = Bytes(
        dynamic_data.begin() + static_cast<std::ptrdiff_t>(offset),
        dynamic_data.begin() + static_cast<std::ptrdiff_t>(offset +
                                                           digest_length));

    if (result.cid != expected_cid ||
        result.application_cryptogram != expected_application_cryptogram) {
        return Result<SdadResult>::failure(
            ErrorCode::SdadFieldMismatch,
            "SDAD CID or application cryptogram differs from the response");
    }

    auto transaction_digest =
        invoke_hash(hash, algorithm, transaction_hash_input);
    if (!transaction_digest.ok()) {
        return Result<SdadResult>::failure(
            transaction_digest.status.code,
            transaction_digest.status.message);
    }
    if (!constant_time_equal(transaction_digest.value,
                             result.transaction_data_hash_code)) {
        return Result<SdadResult>::failure(
            ErrorCode::TransactionHashMismatch,
            "transaction data hash code does not cover the supplied "
            "PDOL/CDOL/GENERATE AC input");
    }

    return Result<SdadResult>::success(std::move(result));
}

OdaVerifier::OdaVerifier(CaPublicKey ca, RsaRecoverFunction recover,
                         HashFunction hash)
    : ca_(std::move(ca)), recover_(std::move(recover)),
      hash_(std::move(hash)) {}

Result<OdaVerification> OdaVerifier::verify(
    const OdaRequest& request, UnpredictableNumberStore& un_store,
    const OdaPolicy& policy) const {
    auto static_roots = parse_ber_tlv(request.static_tlvs);
    if (!static_roots.ok()) {
        return Result<OdaVerification>::failure(
            static_roots.status.code, static_roots.status.message);
    }
    auto dynamic_roots = parse_ber_tlv(request.generate_ac_tlvs);
    if (!dynamic_roots.ok()) {
        return Result<OdaVerification>::failure(
            dynamic_roots.status.code, dynamic_roots.status.message);
    }

    const std::vector<const std::vector<Tlv>*> scopes = {
        &static_roots.value, &dynamic_roots.value};

    if (ca_.rid.size() != 5) {
        return Result<OdaVerification>::failure(
            ErrorCode::InvalidArgument, "CA RID must contain five bytes");
    }

    auto aid = find_unique_across(scopes, Bytes{0x4F});
    if (!aid.ok()) {
        return Result<OdaVerification>::failure(
            aid.status.code, aid.status.message);
    }
    if (aid.value.size() < 5 ||
        !std::equal(ca_.rid.begin(), ca_.rid.end(), aid.value.begin())) {
        return Result<OdaVerification>::failure(
            ErrorCode::CertificateIdentifierMismatch,
            "selected CA RID does not match the application AID");
    }

    auto ca_index = find_unique_across(scopes, Bytes{0x8F});
    if (!ca_index.ok()) {
        return Result<OdaVerification>::failure(
            ca_index.status.code, ca_index.status.message);
    }
    if (ca_index.value.size() != 1 ||
        ca_index.value[0] != ca_.index) {
        return Result<OdaVerification>::failure(
            ErrorCode::CertificateIdentifierMismatch,
            "tag 8F does not select the configured CA public key");
    }

    auto aip_value = find_unique_or(
        scopes, Bytes{0x82}, ErrorCode::AipUnavailable,
        "application AIP tag 82 is missing");
    if (!aip_value.ok()) {
        return Result<OdaVerification>::failure(
            aip_value.status.code, aip_value.status.message);
    }
    auto aip = parse_aip(aip_value.value);
    if (!aip.ok()) {
        return Result<OdaVerification>::failure(
            aip.status.code, aip.status.message);
    }

    auto method_policy = check_method_policy(aip.value, policy);
    if (!method_policy.ok()) {
        return Result<OdaVerification>::failure(
            method_policy.status.code, method_policy.status.message);
    }

    auto pan = find_unique_across(scopes, Bytes{0x5A});
    if (!pan.ok()) {
        return Result<OdaVerification>::failure(
            pan.status.code, pan.status.message);
    }

    auto sat_list = find_unique_or(
        scopes, Bytes{0x9F, 0x4A},
        policy.require_aip_in_static_auth_tag_list
            ? ErrorCode::AipNotAuthenticated
            : ErrorCode::MissingTag,
        "9F4A is missing; AIP cannot be authenticated");
    if (!sat_list.ok() &&
        !(sat_list.status.code == ErrorCode::MissingTag &&
          !policy.require_aip_in_static_auth_tag_list)) {
        return Result<OdaVerification>::failure(
            sat_list.status.code, sat_list.status.message);
    }

    Bytes sat_static_data;
    if (sat_list.ok()) {
        auto sat_data = build_static_auth_data(
            sat_list.value, static_roots.value,
            policy.require_aip_in_static_auth_tag_list);
        if (!sat_data.ok()) {
            return Result<OdaVerification>::failure(
                sat_data.status.code, sat_data.status.message);
        }
        sat_static_data = std::move(sat_data.value);
    }
    const Bytes static_data =
        concat(request.record_static_data, sat_static_data);

    auto issuer_certificate = find_unique_across(scopes, Bytes{0x90});
    auto issuer_remainder = find_optional_across(scopes, Bytes{0x92});
    auto issuer_exponent = find_unique_across(scopes, Bytes{0x9F, 0x32});
    if (!issuer_certificate.ok()) {
        return Result<OdaVerification>::failure(
            issuer_certificate.status.code, issuer_certificate.status.message);
    }
    if (!issuer_remainder.ok()) {
        return Result<OdaVerification>::failure(
            issuer_remainder.status.code, issuer_remainder.status.message);
    }
    if (!issuer_exponent.ok()) {
        return Result<OdaVerification>::failure(
            issuer_exponent.status.code, issuer_exponent.status.message);
    }

    auto issuer = verify_issuer_public_key(
        ca_, issuer_certificate.value, issuer_remainder.value,
        issuer_exponent.value, pan.value, request.today, recover_, hash_);
    if (!issuer.ok()) {
        return Result<OdaVerification>::failure(
            issuer.status.code, issuer.status.message);
    }

    OdaVerification verification;
    verification.issuer = issuer.value;
    verification.aip = aip.value;
    verification.unpredictable_number = request.unpredictable_number;
    verification.method = policy.method;

    if (policy.method == OdaMethod::Sda) {
        auto ssad = find_unique_across(scopes, Bytes{0x93});
        if (!ssad.ok()) {
            return Result<OdaVerification>::failure(
                ssad.status.code, ssad.status.message);
        }
        auto ssad_result = verify_sda_ssad(
            issuer.value.key, ssad.value, static_data, recover_, hash_);
        if (!ssad_result.ok()) {
            return Result<OdaVerification>::failure(
                ssad_result.status.code, ssad_result.status.message);
        }
        return Result<OdaVerification>::success(std::move(verification));
    }

    auto icc_certificate = find_unique_across(scopes, Bytes{0x9F, 0x46});
    auto icc_remainder = find_optional_across(scopes, Bytes{0x9F, 0x48});
    auto icc_exponent = find_unique_across(scopes, Bytes{0x9F, 0x47});
    if (!icc_certificate.ok()) {
        return Result<OdaVerification>::failure(
            icc_certificate.status.code, icc_certificate.status.message);
    }
    if (!icc_remainder.ok()) {
        return Result<OdaVerification>::failure(
            icc_remainder.status.code, icc_remainder.status.message);
    }
    if (!icc_exponent.ok()) {
        return Result<OdaVerification>::failure(
            icc_exponent.status.code, icc_exponent.status.message);
    }

    auto icc = verify_icc_public_key(
        issuer.value.key, icc_certificate.value, icc_remainder.value,
        icc_exponent.value, pan.value, static_data, request.today, recover_,
        hash_);
    if (!icc.ok()) {
        return Result<OdaVerification>::failure(
            icc.status.code, icc.status.message);
    }
    verification.icc = icc.value;

    if (request.unpredictable_number.size() != 4) {
        return Result<OdaVerification>::failure(
            ErrorCode::UnpredictableNumberMissing,
            "the terminal must supply the issued four-byte UN");
    }
    auto response_un = find_unique_across(scopes, Bytes{0x9F, 0x37});
    if (!response_un.ok()) {
        return Result<OdaVerification>::failure(
            response_un.status.code, response_un.status.message);
    }
    if (response_un.value != request.unpredictable_number) {
        return Result<OdaVerification>::failure(
            ErrorCode::UnpredictableNumberMismatch,
            "tag 9F37 differs from the UN issued for this transaction");
    }

    if (policy.require_un_in_transaction_input) {
        const Bytes terminal_transcript =
            concat({&request.pdol_data, &request.cdol_data,
                    &request.cdol2_data});
        if (!contains_subsequence(terminal_transcript,
                                  request.unpredictable_number)) {
            return Result<OdaVerification>::failure(
                ErrorCode::UnpredictableNumberMismatch,
                "terminal PDOL/CDOL data does not carry the issued UN");
        }
    }

    auto sdad = find_unique_across(scopes, Bytes{0x9F, 0x4B});
    if (!sdad.ok()) {
        return Result<OdaVerification>::failure(
            sdad.status.code, sdad.status.message);
    }

    auto reserve =
        un_store.reserve(request.unpredictable_number, request.now_ms);
    if (!reserve.ok()) {
        return Result<OdaVerification>::failure(
            reserve.code, reserve.message);
    }
    ReservationGuard reservation(un_store, request.unpredictable_number);

    if (policy.method == OdaMethod::Dda) {
        auto dda = verify_dda_sdad(icc.value.key, sdad.value,
                                  request.unpredictable_number, recover_, hash_);
        if (!dda.ok()) {
            return Result<OdaVerification>::failure(
                dda.status.code, dda.status.message);
        }
        un_store.commit(request.unpredictable_number);
        reservation.release();
        return Result<OdaVerification>::success(std::move(verification));
    }

    auto cid = find_unique_across(scopes, Bytes{0x9F, 0x27});
    auto ac = find_unique_across(scopes, Bytes{0x9F, 0x26});
    if (!cid.ok()) {
        return Result<OdaVerification>::failure(cid.status.code,
                                               cid.status.message);
    }
    if (!ac.ok()) {
        return Result<OdaVerification>::failure(ac.status.code,
                                               ac.status.message);
    }

    auto transaction_input = build_cda_transaction_hash_input(
        request.pdol_data, request.cdol_data, request.cdol2_data,
        request.generate_ac_tlvs);
    if (!transaction_input.ok()) {
        return Result<OdaVerification>::failure(
            transaction_input.status.code, transaction_input.status.message);
    }

    auto cda = verify_cda_sdad(
        icc.value.key, sdad.value, cid.value, ac.value,
        request.unpredictable_number, transaction_input.value, recover_, hash_);
    if (!cda.ok()) {
        return Result<OdaVerification>::failure(cda.status.code,
                                               cda.status.message);
    }

    verification.cid = cid.value;
    verification.application_cryptogram = ac.value;

    un_store.commit(request.unpredictable_number);
    reservation.release();
    return Result<OdaVerification>::success(std::move(verification));
}

}  // namespace emv
