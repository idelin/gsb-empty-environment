#include "emv/certificates.hpp"

#include <algorithm>

namespace emv {
namespace {

constexpr std::uint8_t kRecoveredHeader = 0x6A;
constexpr std::uint8_t kRecoveredTrailer = 0xBC;
constexpr std::uint8_t kIssuerCertificateFormat = 0x02;
constexpr std::uint8_t kIccCertificateFormat = 0x04;
constexpr std::uint8_t kRsaAlgorithm = 0x01;
constexpr std::uint8_t kBrowserPadding = 0xBB;

Result<EmvDate> parse_expiry(const Bytes& value) {
    if (value.size() != 2) {
        return Result<EmvDate>::failure(
            ErrorCode::InvalidCertificate,
            "certificate expiry date must be two bytes");
    }

    const std::uint8_t month_hi = value[0] >> 4;
    const std::uint8_t month_lo = value[0] & 0x0F;
    const std::uint8_t year_hi = value[1] >> 4;
    const std::uint8_t year_lo = value[1] & 0x0F;
    if (month_hi > 9 || month_lo > 9 || year_hi > 9 || year_lo > 9) {
        return Result<EmvDate>::failure(
            ErrorCode::InvalidCertificate,
            "certificate expiry date is not packed BCD");
    }

    const std::uint8_t month =
        static_cast<std::uint8_t>(month_hi * 10 + month_lo);
    if (month == 0 || month > 12) {
        return Result<EmvDate>::failure(
            ErrorCode::InvalidCertificate,
            "certificate expiry month is outside 01..12");
    }

    const std::uint8_t yy =
        static_cast<std::uint8_t>(year_hi * 10 + year_lo);
    const std::uint16_t year =
        yy <= 49 ? static_cast<std::uint16_t>(2000 + yy)
                 : static_cast<std::uint16_t>(1900 + yy);

    return Result<EmvDate>::success(EmvDate{year, month});
}

bool valid_date(const EmvDate& date) {
    return date.year >= 1900 && date.year <= 2099 &&
           date.month >= 1 && date.month <= 12;
}

Bytes normalize_pan_to(const Bytes& pan, std::size_t byte_count) {
    Bytes result;
    result.reserve(byte_count);
    for (std::size_t i = 0; i < byte_count; ++i) {
        result.push_back(i < pan.size() ? pan[i] : 0xFF);
    }
    return result;
}

bool issuer_identifier_matches_pan(const Bytes& identifier,
                                   const Bytes& pan) {
    if (identifier.size() != 4) {
        return false;
    }

    std::string digits;
    bool padding_seen = false;
    for (std::uint8_t byte : pan) {
        const std::uint8_t high = byte >> 4;
        const std::uint8_t low = byte & 0x0F;
        for (std::uint8_t nibble : {high, low}) {
            if (nibble <= 9) {
                if (digits.size() >= 8) {
                    break;
                }
                digits.push_back(static_cast<char>('0' + nibble));
            } else if (nibble == 0x0F) {
                padding_seen = true;
                break;
            } else {
                return false;
            }
        }
        if (padding_seen || digits.size() >= 8) {
            break;
        }
    }

    if (digits.size() < 3) {
        return false;
    }

    const std::string encoded = hex(identifier);
    const std::size_t max_digits = std::min<std::size_t>(8, digits.size());
    for (std::size_t digits_used = 3; digits_used <= max_digits;
         ++digits_used) {
        std::string candidate = digits.substr(0, digits_used);
        candidate.append(8 - digits_used, 'F');
        if (encoded == candidate) {
            return true;
        }
    }
    return false;
}

Result<HashAlgorithm> certificate_hash_algorithm(std::uint8_t value) {
    switch (value) {
        case 0x01:
            return Result<HashAlgorithm>::success(HashAlgorithm::Sha1);
        case 0x02:
            return Result<HashAlgorithm>::success(HashAlgorithm::Sha256);
        default:
            return Result<HashAlgorithm>::failure(
                ErrorCode::InvalidCertificate,
                "unsupported certificate hash algorithm indicator");
    }
}

bool all_browser_padding(const Bytes& value, std::size_t begin,
                         std::size_t end) {
    return std::all_of(value.begin() + static_cast<std::ptrdiff_t>(begin),
                       value.begin() + static_cast<std::ptrdiff_t>(end),
                       [](std::uint8_t byte) {
                           return byte == kBrowserPadding;
                       });
}

Result<Bytes> reconstruct_modulus(
    const Bytes& recovered, std::size_t key_data_begin,
    std::size_t key_data_end, std::size_t declared_modulus_length,
    const Bytes& remainder) {
    const std::size_t available = key_data_end - key_data_begin;
    Bytes modulus;

    if (declared_modulus_length <= available) {
        if (!remainder.empty()) {
            return Result<Bytes>::failure(
                ErrorCode::CertificateRemainderMismatch,
                "remainder supplied for a certificate containing the full "
                "modulus");
        }
        if (!all_browser_padding(recovered, key_data_begin +
                                              declared_modulus_length,
                                 key_data_end)) {
            return Result<Bytes>::failure(
                ErrorCode::InvalidCertificate,
                "certificate key field has invalid 0xBB padding");
        }
        modulus.insert(modulus.end(),
                       recovered.begin() + static_cast<std::ptrdiff_t>(
                                                key_data_begin),
                       recovered.begin() + static_cast<std::ptrdiff_t>(
                                                key_data_begin +
                                                declared_modulus_length));
    } else {
        const std::size_t expected_remainder =
            declared_modulus_length - available;
        if (remainder.size() != expected_remainder) {
            return Result<Bytes>::failure(
                ErrorCode::CertificateRemainderMismatch,
                "certificate remainder length does not match the declared "
                "public key length");
        }
        modulus.insert(modulus.end(),
                       recovered.begin() + static_cast<std::ptrdiff_t>(
                                                key_data_begin),
                       recovered.begin() + static_cast<std::ptrdiff_t>(
                                                key_data_end));
        modulus.insert(modulus.end(), remainder.begin(), remainder.end());
    }

    if (modulus.size() != declared_modulus_length) {
        return Result<Bytes>::failure(
            ErrorCode::InvalidCertificate,
            "reconstructed modulus length mismatch");
    }
    return Result<Bytes>::success(std::move(modulus));
}

}  // namespace

std::size_t hash_length(HashAlgorithm algorithm) noexcept {
    switch (algorithm) {
        case HashAlgorithm::Sha1:
            return 20;
        case HashAlgorithm::Sha256:
            return 32;
    }
    return 0;
}

Result<Bytes> invoke_hash(const HashFunction& hash,
                          HashAlgorithm algorithm,
                          const Bytes& input) {
    const std::size_t expected_length = hash_length(algorithm);
    if (expected_length == 0) {
        return Result<Bytes>::failure(
            ErrorCode::HashUnavailable,
            "unsupported hash algorithm");
    }
    if (!hash) {
        return Result<Bytes>::failure(
            ErrorCode::HashUnavailable, "hash callback is not configured");
    }

    Bytes digest = hash(algorithm, input);
    if (digest.size() != expected_length) {
        return Result<Bytes>::failure(
            ErrorCode::HashUnavailable,
            "hash callback returned a digest of the wrong length");
    }
    return Result<Bytes>::success(std::move(digest));
}

Result<Bytes> invoke_recovery(const RsaRecoverFunction& recover,
                              const RsaPublicKey& key,
                              const Bytes& signature) {
    if (!recover) {
        return Result<Bytes>::failure(
            ErrorCode::RecoveryUnavailable,
            "RSA public-key recovery callback is not configured");
    }
    if (key.modulus.empty() || key.exponent.empty()) {
        return Result<Bytes>::failure(
            ErrorCode::InvalidArgument,
            "RSA public key and exponent must be non-empty");
    }

    Bytes recovered = recover(key, signature);
    if (recovered.size() != key.modulus.size()) {
        return Result<Bytes>::failure(
            ErrorCode::RecoverySizeMismatch,
            "RSA recovery must return a message as long as the modulus");
    }
    return Result<Bytes>::success(std::move(recovered));
}

Result<IssuerPublicKey> verify_issuer_public_key(
    const CaPublicKey& ca, const Bytes& certificate, const Bytes& remainder,
    const Bytes& exponent, const Bytes& pan, const EmvDate& today,
    const RsaRecoverFunction& recover, const HashFunction& hash) {
    if (ca.rid.size() != 5) {
        return Result<IssuerPublicKey>::failure(
            ErrorCode::InvalidArgument,
            "CA RID must contain exactly five bytes");
    }
    if (!valid_date(today)) {
        return Result<IssuerPublicKey>::failure(
            ErrorCode::InvalidArgument, "current date is invalid");
    }

    auto recovered = invoke_recovery(recover, ca.key, certificate);
    if (!recovered.ok()) {
        return Result<IssuerPublicKey>::failure(
            recovered.status.code, recovered.status.message);
    }

    const Bytes& data = recovered.value;
    constexpr std::size_t prefix = 15;
    if (data.size() < prefix + 21) {
        return Result<IssuerPublicKey>::failure(
            ErrorCode::InvalidCertificate, "issuer certificate is too short");
    }
    if (data[0] != kRecoveredHeader ||
        data[1] != kIssuerCertificateFormat ||
        data.back() != kRecoveredTrailer) {
        return Result<IssuerPublicKey>::failure(
            ErrorCode::InvalidCertificate,
            "issuer certificate header, format or trailer is invalid");
    }

    auto algorithm = certificate_hash_algorithm(data[11]);
    if (!algorithm.ok()) {
        return Result<IssuerPublicKey>::failure(
            algorithm.status.code, algorithm.status.message);
    }
    const std::size_t digest_length = hash_length(algorithm.value);

    if (data[12] != kRsaAlgorithm) {
        return Result<IssuerPublicKey>::failure(
            ErrorCode::InvalidCertificate,
            "issuer public key algorithm is not RSA");
    }

    const std::size_t declared_modulus_length = data[13];
    const std::size_t declared_exponent_length = data[14];
    if (declared_modulus_length == 0 ||
        declared_exponent_length == 0 ||
        exponent.size() != declared_exponent_length) {
        return Result<IssuerPublicKey>::failure(
            ErrorCode::CertificateExponentMismatch,
            "issuer key length or exponent length is inconsistent");
    }
    if (data.size() < prefix + digest_length + 1) {
        return Result<IssuerPublicKey>::failure(
            ErrorCode::InvalidCertificate,
            "issuer certificate does not contain a hash result");
    }

    const std::size_t key_field_length =
        data.size() - prefix - digest_length - 1;
    auto modulus = reconstruct_modulus(
        data, prefix, prefix + key_field_length, declared_modulus_length,
        remainder);
    if (!modulus.ok()) {
        return Result<IssuerPublicKey>::failure(
            modulus.status.code, modulus.status.message);
    }

    auto expected_hash = invoke_hash(
        hash, algorithm.value, concat({&remainder, &exponent}));
    if (!expected_hash.ok()) {
        return Result<IssuerPublicKey>::failure(
            expected_hash.status.code, expected_hash.status.message);
    }
    const Bytes recovered_hash(
        data.begin() + static_cast<std::ptrdiff_t>(prefix + key_field_length),
        data.begin() + static_cast<std::ptrdiff_t>(prefix + key_field_length +
                                                  digest_length));
    if (!constant_time_equal(expected_hash.value, recovered_hash)) {
        return Result<IssuerPublicKey>::failure(
            ErrorCode::CertificateHashMismatch,
            "issuer public key remainder/exponent hash mismatch");
    }

    const Bytes identifier(data.begin() + 2, data.begin() + 6);
    if (!issuer_identifier_matches_pan(identifier, pan)) {
        return Result<IssuerPublicKey>::failure(
            ErrorCode::CertificateIdentifierMismatch,
            "issuer identifier does not match the PAN prefix");
    }

    auto expiry = parse_expiry(Bytes(data.begin() + 6, data.begin() + 8));
    if (!expiry.ok()) {
        return Result<IssuerPublicKey>::failure(
            expiry.status.code, expiry.status.message);
    }
    if (!certificate_date_valid(expiry.value, today)) {
        return Result<IssuerPublicKey>::failure(
            ErrorCode::CertificateExpired,
            "issuer public key certificate has expired");
    }

    IssuerPublicKey result;
    result.key.modulus = std::move(modulus.value);
    result.key.exponent = exponent;
    result.issuer_identifier = identifier;
    result.serial_number = Bytes(data.begin() + 8, data.begin() + 11);
    result.expiry = expiry.value;
    result.hash_algorithm = algorithm.value;
    return Result<IssuerPublicKey>::success(std::move(result));
}

Result<IccPublicKey> verify_icc_public_key(
    const RsaPublicKey& issuer_key, const Bytes& certificate,
    const Bytes& remainder, const Bytes& exponent, const Bytes& pan,
    const Bytes& static_data, const EmvDate& today,
    const RsaRecoverFunction& recover, const HashFunction& hash) {
    if (!valid_date(today)) {
        return Result<IccPublicKey>::failure(
            ErrorCode::InvalidArgument, "current date is invalid");
    }

    auto recovered = invoke_recovery(recover, issuer_key, certificate);
    if (!recovered.ok()) {
        return Result<IccPublicKey>::failure(
            recovered.status.code, recovered.status.message);
    }

    const Bytes& data = recovered.value;
    constexpr std::size_t prefix = 21;
    if (data.size() < prefix + 21) {
        return Result<IccPublicKey>::failure(
            ErrorCode::InvalidCertificate, "ICC certificate is too short");
    }
    if (data[0] != kRecoveredHeader ||
        data[1] != kIccCertificateFormat ||
        data.back() != kRecoveredTrailer) {
        return Result<IccPublicKey>::failure(
            ErrorCode::InvalidCertificate,
            "ICC certificate header, format or trailer is invalid");
    }

    const Bytes certificate_pan(data.begin() + 2, data.begin() + 12);
    if (certificate_pan != normalize_pan_to(pan, 10)) {
        return Result<IccPublicKey>::failure(
            ErrorCode::CertificatePanMismatch,
            "ICC certificate PAN does not match tag 5A");
    }

    auto algorithm = certificate_hash_algorithm(data[17]);
    if (!algorithm.ok()) {
        return Result<IccPublicKey>::failure(
            algorithm.status.code, algorithm.status.message);
    }
    const std::size_t digest_length = hash_length(algorithm.value);

    if (data[18] != kRsaAlgorithm) {
        return Result<IccPublicKey>::failure(
            ErrorCode::InvalidCertificate,
            "ICC public key algorithm is not RSA");
    }

    const std::size_t declared_modulus_length = data[19];
    const std::size_t declared_exponent_length = data[20];
    if (declared_modulus_length == 0 ||
        declared_exponent_length == 0 ||
        exponent.size() != declared_exponent_length) {
        return Result<IccPublicKey>::failure(
            ErrorCode::CertificateExponentMismatch,
            "ICC key length or exponent length is inconsistent");
    }
    if (data.size() < prefix + digest_length + 1) {
        return Result<IccPublicKey>::failure(
            ErrorCode::InvalidCertificate,
            "ICC certificate does not contain a hash result");
    }

    const std::size_t key_field_length =
        data.size() - prefix - digest_length - 1;
    auto modulus = reconstruct_modulus(
        data, prefix, prefix + key_field_length, declared_modulus_length,
        remainder);
    if (!modulus.ok()) {
        return Result<IccPublicKey>::failure(
            modulus.status.code, modulus.status.message);
    }

    auto expected_hash = invoke_hash(
        hash, algorithm.value,
        concat({&remainder, &exponent, &static_data}));
    if (!expected_hash.ok()) {
        return Result<IccPublicKey>::failure(
            expected_hash.status.code, expected_hash.status.message);
    }
    const Bytes recovered_hash(
        data.begin() + static_cast<std::ptrdiff_t>(prefix + key_field_length),
        data.begin() + static_cast<std::ptrdiff_t>(prefix + key_field_length +
                                                  digest_length));
    if (!constant_time_equal(expected_hash.value, recovered_hash)) {
        return Result<IccPublicKey>::failure(
            ErrorCode::CertificateHashMismatch,
            "ICC public key and static data hash mismatch");
    }

    auto expiry = parse_expiry(Bytes(data.begin() + 12, data.begin() + 14));
    if (!expiry.ok()) {
        return Result<IccPublicKey>::failure(
            expiry.status.code, expiry.status.message);
    }
    if (!certificate_date_valid(expiry.value, today)) {
        return Result<IccPublicKey>::failure(
            ErrorCode::CertificateExpired,
            "ICC public key certificate has expired");
    }

    IccPublicKey result;
    result.key.modulus = std::move(modulus.value);
    result.key.exponent = exponent;
    result.pan = certificate_pan;
    result.serial_number = Bytes(data.begin() + 14, data.begin() + 17);
    result.expiry = expiry.value;
    result.hash_algorithm = algorithm.value;
    return Result<IccPublicKey>::success(std::move(result));
}

Result<Bytes> build_static_auth_data(const Bytes& tag_list,
                                     const std::vector<Tlv>& card_tlvs,
                                     bool require_aip) {
    auto tags = parse_tag_list(tag_list);
    if (!tags.ok()) {
        return Result<Bytes>::failure(tags.status.code,
                                      tags.status.message);
    }

    bool has_aip = false;
    for (const Bytes& tag : tags.value) {
        if (tag == Bytes{0x82}) {
            has_aip = true;
            break;
        }
    }
    if (require_aip && !has_aip) {
        return Result<Bytes>::failure(
            ErrorCode::AipNotAuthenticated,
            "9F4A does not include tag 82; AIP is not authenticated");
    }

    Bytes result;
    for (const Bytes& tag : tags.value) {
        auto value = find_unique_tag(card_tlvs, tag);
        if (!value.ok()) {
            return Result<Bytes>::failure(value.status.code,
                                          value.status.message);
        }
        if (tag == Bytes{0x82} && value.value.size() != 2) {
            return Result<Bytes>::failure(
                ErrorCode::AipUnavailable,
                "AIP included in static authentication data is not two bytes");
        }
        result.insert(result.end(), value.value.begin(), value.value.end());
    }

    return Result<Bytes>::success(std::move(result));
}

bool certificate_date_valid(const EmvDate& expiry, const EmvDate& today) {
    if (!valid_date(expiry) || !valid_date(today)) {
        return false;
    }
    const std::uint32_t expiry_month =
        static_cast<std::uint32_t>(expiry.year) * 12u + expiry.month;
    const std::uint32_t current_month =
        static_cast<std::uint32_t>(today.year) * 12u + today.month;
    return current_month <= expiry_month;
}

}  // namespace emv
