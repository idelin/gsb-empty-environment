#include "cose/encrypt0.h"

#include "cbor_deterministic.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <exception>
#include <limits>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace cose {
namespace {

using detail::CborKind;
using detail::CborReader;
using detail::CborValue;
using detail::ParseError;

struct HeaderInfo {
    bool has_alg = false;
    std::int64_t alg = 0;

    bool has_crit = false;
    std::vector<std::int64_t> crit;

    bool has_kid = false;
    std::vector<std::uint8_t> kid;

    bool has_iv = false;
    std::vector<std::uint8_t> iv;

    std::vector<std::vector<std::uint8_t>> encoded_keys;
    std::set<std::int64_t> integer_labels;
};

VerifyResult make_failure(ErrorCode code, std::string message) {
    VerifyResult result;
    result.code = code;
    result.message = std::move(message);
    return result;
}

bool integer_value(const CborValue& value, std::int64_t& out) {
    const std::uint64_t max_signed =
        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (value.kind == CborKind::unsigned_integer &&
        value.argument <= max_signed) {
        out = static_cast<std::int64_t>(value.argument);
        return true;
    }
    if (value.kind == CborKind::negative_integer &&
        value.argument <= max_signed) {
        out = -1 - static_cast<std::int64_t>(value.argument);
        return true;
    }
    return false;
}

bool extract_header(
    const CborValue& map,
    bool is_protected,
    HeaderInfo& info,
    VerifyResult& failure) {
    for (const auto& entry : map.entries) {
        const CborValue& key = entry.first;
        const CborValue& value = entry.second;

        info.encoded_keys.push_back(key.encoded);

        std::int64_t label = 0;
        if (integer_value(key, label)) {
            info.integer_labels.insert(label);
        }

        if (label == 1) {
            if (!is_protected) {
                failure = make_failure(
                    ErrorCode::algorithm_unprotected,
                    "alg (1) must be in the protected header");
                return false;
            }
            if (!integer_value(value, info.alg)) {
                failure = make_failure(
                    ErrorCode::header_type_invalid,
                    "alg (1) must be an integer");
                return false;
            }
            info.has_alg = true;
            continue;
        }

        if (label == 2) {
            if (!is_protected) {
                failure = make_failure(
                    ErrorCode::critical_in_unprotected,
                    "crit (2) must be in the protected header");
                return false;
            }
            if (value.kind != CborKind::array || value.items.empty()) {
                failure = make_failure(
                    ErrorCode::critical_invalid,
                    "crit (2) must be a non-empty array");
                return false;
            }

            std::set<std::int64_t> seen;
            for (const CborValue& item : value.items) {
                std::int64_t critical_label = 0;
                if (!integer_value(item, critical_label)) {
                    failure = make_failure(
                        ErrorCode::critical_invalid,
                        "crit (2) entries must be integer header labels");
                    return false;
                }
                if (!seen.insert(critical_label).second) {
                    failure = make_failure(
                        ErrorCode::critical_invalid,
                        "crit (2) contains a duplicate label");
                    return false;
                }
                info.crit.push_back(critical_label);
            }
            info.has_crit = true;
            continue;
        }

        if (label == 4) {
            if (value.kind != CborKind::byte_string) {
                failure = make_failure(
                    ErrorCode::header_type_invalid,
                    "kid (4) must be a byte string");
                return false;
            }
            info.kid = value.bytes;
            info.has_kid = true;
            continue;
        }

        if (label == 5) {
            if (value.kind != CborKind::byte_string) {
                failure = make_failure(
                    ErrorCode::header_type_invalid,
                    "IV (5) must be a byte string");
                return false;
            }
            info.iv = value.bytes;
            info.has_iv = true;
            continue;
        }
    }
    return true;
}

bool parse_protected_header(
    ByteView protected_bytes,
    std::size_t max_depth,
    HeaderInfo& info,
    VerifyResult& failure) {
    if (protected_bytes.empty()) {
        return true;
    }

    CborReader reader(protected_bytes, max_depth);
    CborValue map;
    ParseError error;
    if (!reader.parse_value(map, error) || !reader.at_end()) {
        failure = make_failure(
            error.code == ErrorCode::ok ? ErrorCode::malformed_cbor
                                        : error.code,
            "invalid protected header CBOR: " + error.message);
        return false;
    }
    if (map.kind != CborKind::map) {
        failure = make_failure(
            ErrorCode::protected_header_not_map,
            "non-empty protected header must be a CBOR map");
        return false;
    }
    return extract_header(map, true, info, failure);
}

bool keys_conflict(const HeaderInfo& protected_info, const HeaderInfo& unprotected_info) {
    for (const auto& protected_key : protected_info.encoded_keys) {
        for (const auto& unprotected_key : unprotected_info.encoded_keys) {
            if (protected_key == unprotected_key) {
                return true;
            }
        }
    }
    return false;
}

bool critical_is_supported(std::int64_t label) {
    return label == 1 || label == 2 || label == 3 || label == 4 || label == 5;
}

void append_head(
    std::vector<std::uint8_t>& output,
    std::uint8_t major_type,
    std::uint64_t argument) {
    if (argument < 24U) {
        output.push_back(static_cast<std::uint8_t>(
            (static_cast<unsigned>(major_type) << 5U) |
            static_cast<unsigned>(argument)));
        return;
    }
    if (argument <= 0xffU) {
        output.push_back(static_cast<std::uint8_t>(
            (static_cast<unsigned>(major_type) << 5U) | 24U));
        output.push_back(static_cast<std::uint8_t>(argument));
        return;
    }
    if (argument <= 0xffffU) {
        output.push_back(static_cast<std::uint8_t>(
            (static_cast<unsigned>(major_type) << 5U) | 25U));
        output.push_back(static_cast<std::uint8_t>(argument >> 8U));
        output.push_back(static_cast<std::uint8_t>(argument));
        return;
    }
    if (argument <= 0xffffffffU) {
        output.push_back(static_cast<std::uint8_t>(
            (static_cast<unsigned>(major_type) << 5U) | 26U));
        for (int shift = 24; shift >= 0; shift -= 8) {
            output.push_back(static_cast<std::uint8_t>(
                argument >> static_cast<unsigned>(shift)));
        }
        return;
    }

    output.push_back(static_cast<std::uint8_t>(
        (static_cast<unsigned>(major_type) << 5U) | 27U));
    for (int shift = 56; shift >= 0; shift -= 8) {
        output.push_back(static_cast<std::uint8_t>(
            argument >> static_cast<unsigned>(shift)));
    }
}

void append_bytes(
    std::vector<std::uint8_t>& output,
    std::uint8_t major_type,
    ByteView bytes) {
    const std::uint64_t length = static_cast<std::uint64_t>(bytes.size);
    append_head(output, major_type, length);
    if (!bytes.empty()) {
        output.insert(output.end(), bytes.data, bytes.data + bytes.size);
    }
}

std::vector<std::uint8_t> build_enc_structure(
    ByteView protected_bytes,
    ByteView external_aad) {
    static constexpr char kContext[] = "Encrypt0";

    std::vector<std::uint8_t> encoded;
    encoded.reserve(
        protected_bytes.size + external_aad.size + sizeof(kContext) + 3U);
    append_head(encoded, 4U, 3U);
    append_bytes(
        encoded,
        3U,
        ByteView(
            reinterpret_cast<const std::uint8_t*>(kContext),
            sizeof(kContext) - 1U));
    append_bytes(encoded, 2U, protected_bytes);
    append_bytes(encoded, 2U, external_aad);
    return encoded;
}

std::string copy_key_id(ByteView key_id) {
    if (key_id.empty()) {
        return {};
    }
    return std::string(
        reinterpret_cast<const char*>(key_id.data),
        key_id.size);
}

VerifyResult verify_impl(
    Encrypt0Verifier& verifier,
    const VerifyOptions& options,
    ByteView cose_message,
    ByteView external_aad,
    AeadDecryptCallback callback,
    void* callback_context) {
    if (callback == nullptr) {
        return make_failure(
            ErrorCode::callback_missing,
            "AEAD decrypt callback is required");
    }

    CborReader reader(cose_message, options.max_cbor_depth);
    ParseError parse_error;
    std::uint8_t major = 0;
    std::uint64_t argument = 0;
    std::uint8_t additional_info = 0;

    if (!reader.read_head(major, argument, additional_info, parse_error)) {
        return make_failure(parse_error.code, parse_error.message);
    }

    if (major == 6U) {
        if (argument != 16U) {
            return make_failure(
                ErrorCode::invalid_tag,
                "only CBOR tag 16 is accepted");
        }
        if (!reader.read_head(major, argument, additional_info, parse_error)) {
            return make_failure(parse_error.code, parse_error.message);
        }
    }

    if (major != 4U || argument != 3U) {
        return make_failure(
            ErrorCode::invalid_structure,
            "COSE_Encrypt0 must be a 3-element array");
    }

    if (!reader.read_head(major, argument, additional_info, parse_error)) {
        return make_failure(parse_error.code, parse_error.message);
    }
    if (major != 2U) {
        return make_failure(
            ErrorCode::invalid_structure,
            "protected header must be a byte string");
    }
    ByteView protected_bytes;
    if (!reader.read_span(argument, protected_bytes, parse_error)) {
        return make_failure(parse_error.code, parse_error.message);
    }

    CborValue unprotected_value;
    if (!reader.parse_value(unprotected_value, parse_error)) {
        return make_failure(parse_error.code, parse_error.message);
    }
    if (unprotected_value.kind != CborKind::map) {
        return make_failure(
            ErrorCode::header_not_map,
            "unprotected header must be a CBOR map");
    }

    if (!reader.read_head(major, argument, additional_info, parse_error)) {
        return make_failure(parse_error.code, parse_error.message);
    }
    if (major != 2U) {
        return make_failure(
            ErrorCode::invalid_structure,
            "ciphertext must be a byte string");
    }
    ByteView ciphertext;
    if (!reader.read_span(argument, ciphertext, parse_error)) {
        return make_failure(parse_error.code, parse_error.message);
    }
    if (!reader.at_end()) {
        return make_failure(
            ErrorCode::trailing_data,
            "trailing bytes after COSE_Encrypt0");
    }

    HeaderInfo protected_info;
    HeaderInfo unprotected_info;
    VerifyResult failure;
    if (!parse_protected_header(
            protected_bytes,
            options.max_cbor_depth,
            protected_info,
            failure)) {
        return failure;
    }
    if (!extract_header(
            unprotected_value,
            false,
            unprotected_info,
            failure)) {
        return failure;
    }

    if (keys_conflict(protected_info, unprotected_info)) {
        return make_failure(
            ErrorCode::duplicate_header,
            "header parameter appears in both protected and unprotected headers");
    }

    if (!protected_info.has_alg) {
        return make_failure(
            ErrorCode::algorithm_missing,
            "alg (1) is required in the protected header");
    }

    Algorithm algorithm;
    if (protected_info.alg == 3) {
        algorithm = Algorithm::a256gcm;
    } else if (protected_info.alg == 24) {
        algorithm = Algorithm::chacha20_poly1305;
    } else {
        return make_failure(
            ErrorCode::algorithm_not_allowed,
            "only A256GCM (3) and ChaCha20/Poly1305 (24) are allowed");
    }

    if (protected_info.has_crit) {
        for (const std::int64_t label : protected_info.crit) {
            if (!critical_is_supported(label)) {
                return make_failure(
                    ErrorCode::critical_unknown,
                    "unknown critical header label");
            }
            if (protected_info.integer_labels.count(label) == 0) {
                return make_failure(
                    ErrorCode::critical_not_present,
                    "critical header label is not present in protected header");
            }
        }
    }

    if (!protected_info.has_iv && !unprotected_info.has_iv) {
        return make_failure(
            ErrorCode::iv_missing,
            "IV (5) is required");
    }

    const std::vector<std::uint8_t>& iv =
        protected_info.has_iv ? protected_info.iv : unprotected_info.iv;
    if (iv.size() != 12U) {
        return make_failure(
            ErrorCode::iv_invalid_length,
            "IV (5) must be exactly 12 bytes");
    }

    const std::vector<std::uint8_t>& kid =
        protected_info.has_kid ? protected_info.kid : unprotected_info.kid;
    std::array<std::uint8_t, 12> nonce{};
    std::copy(iv.begin(), iv.end(), nonce.begin());

    const NonceObservation observation = verifier.nonce_guard().observe(
        ByteView(kid),
        algorithm,
        nonce);
    if (observation == NonceObservation::duplicate) {
        return make_failure(
            ErrorCode::nonce_reused,
            "IV/nonce reuse detected for this key and algorithm");
    }
    if (observation == NonceObservation::limit_reached) {
        return make_failure(
            ErrorCode::nonce_limit_reached,
            "per-key nonce observation limit reached");
    }

    const std::vector<std::uint8_t> aad =
        build_enc_structure(protected_bytes, external_aad);
    AeadDecryptRequest request{
        algorithm,
        ByteView(kid),
        ByteView(nonce),
        ByteView(aad),
        ciphertext};

    VerifyResult result;
    std::string callback_error;
    if (!callback(
            callback_context,
            request,
            result.plaintext,
            callback_error)) {
        result.code = ErrorCode::aead_failed;
        result.message = callback_error.empty()
            ? "AEAD authentication or decryption failed"
            : "AEAD authentication or decryption failed: " + callback_error;
        return result;
    }
    return result;
}

}  // namespace

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::ok:
            return "ok";
        case ErrorCode::malformed_cbor:
            return "malformed_cbor";
        case ErrorCode::non_canonical_cbor:
            return "non_canonical_cbor";
        case ErrorCode::trailing_data:
            return "trailing_data";
        case ErrorCode::invalid_tag:
            return "invalid_tag";
        case ErrorCode::invalid_structure:
            return "invalid_structure";
        case ErrorCode::protected_header_not_map:
            return "protected_header_not_map";
        case ErrorCode::header_not_map:
            return "header_not_map";
        case ErrorCode::duplicate_header:
            return "duplicate_header";
        case ErrorCode::algorithm_missing:
            return "algorithm_missing";
        case ErrorCode::algorithm_unprotected:
            return "algorithm_unprotected";
        case ErrorCode::algorithm_not_allowed:
            return "algorithm_not_allowed";
        case ErrorCode::critical_in_unprotected:
            return "critical_in_unprotected";
        case ErrorCode::critical_invalid:
            return "critical_invalid";
        case ErrorCode::critical_unknown:
            return "critical_unknown";
        case ErrorCode::critical_not_present:
            return "critical_not_present";
        case ErrorCode::header_type_invalid:
            return "header_type_invalid";
        case ErrorCode::iv_missing:
            return "iv_missing";
        case ErrorCode::iv_invalid_length:
            return "iv_invalid_length";
        case ErrorCode::nonce_reused:
            return "nonce_reused";
        case ErrorCode::nonce_limit_reached:
            return "nonce_limit_reached";
        case ErrorCode::callback_missing:
            return "callback_missing";
        case ErrorCode::aead_failed:
            return "aead_failed";
        case ErrorCode::internal_error:
            return "internal_error";
    }
    return "unknown";
}

NonceReuseGuard::NonceReuseGuard(std::uint64_t max_nonces_per_key)
    : max_nonces_per_key_(max_nonces_per_key) {}

bool NonceReuseGuard::KeyIdentity::operator<(
    const KeyIdentity& other) const noexcept {
    return std::tie(key_id, algorithm) <
        std::tie(other.key_id, other.algorithm);
}

NonceObservation NonceReuseGuard::observe(
    ByteView key_id,
    Algorithm algorithm,
    const std::array<std::uint8_t, 12>& nonce) {
    const KeyIdentity identity{copy_key_id(key_id), algorithm};

    std::lock_guard<std::mutex> lock(mutex_);
    KeyState& state = states_[identity];
    if (state.nonces.find(nonce) != state.nonces.end()) {
        return NonceObservation::duplicate;
    }
    if (state.count >= max_nonces_per_key_) {
        return NonceObservation::limit_reached;
    }
    state.nonces.insert(nonce);
    ++state.count;
    return NonceObservation::accepted;
}

std::size_t NonceReuseGuard::observed_count(
    ByteView key_id,
    Algorithm algorithm) const {
    const KeyIdentity identity{copy_key_id(key_id), algorithm};

    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = states_.find(identity);
    if (found == states_.end()) {
        return 0;
    }
    return static_cast<std::size_t>(found->second.count);
}

void NonceReuseGuard::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    states_.clear();
}

Encrypt0Verifier::Encrypt0Verifier()
    : options_(),
      nonce_guard_(options_.max_nonces_per_key) {}

Encrypt0Verifier::Encrypt0Verifier(VerifyOptions options)
    : options_(options),
      nonce_guard_(options.max_nonces_per_key) {}

VerifyResult Encrypt0Verifier::verify_and_decrypt(
    ByteView cose_message,
    ByteView external_aad,
    AeadDecryptCallback callback,
    void* callback_context) {
    try {
        return verify_impl(
            *this,
            options_,
            cose_message,
            external_aad,
            callback,
            callback_context);
    } catch (const std::exception& exception) {
        return make_failure(
            ErrorCode::internal_error,
            std::string("internal failure: ") + exception.what());
    } catch (...) {
        return make_failure(
            ErrorCode::internal_error,
            "internal failure");
    }
}

NonceReuseGuard& Encrypt0Verifier::nonce_guard() noexcept {
    return nonce_guard_;
}

const NonceReuseGuard& Encrypt0Verifier::nonce_guard() const noexcept {
    return nonce_guard_;
}

void Encrypt0Verifier::reset_nonce_history() {
    nonce_guard_.clear();
}

}  // namespace cose
