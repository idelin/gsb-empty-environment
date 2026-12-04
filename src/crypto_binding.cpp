#include "eapfast/crypto_binding.hpp"

#include "eapfast/crypto.hpp"
#include "eapfast/tlv.hpp"

#include <algorithm>
#include <set>

namespace eapfast {
namespace {

constexpr std::uint8_t crypto_binding_version = 1;
constexpr std::uint8_t subtype_request = 0;
constexpr std::uint8_t subtype_response = 1;
constexpr std::size_t binding_body_size = 56;
constexpr std::size_t mac_offset = 40;

struct BindingBody {
    std::uint8_t version = 0;
    std::uint8_t reserved = 0;
    std::uint8_t received_version = 0;
    std::uint8_t subtype = 0;
    Bytes nonce;
    Bytes compound_mac;
};

const std::set<std::uint16_t>& protocol_known_types() {
    static const std::set<std::uint16_t> values = {
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12,
        13, 14, 15, 16, 17, 18, 19, 20};
    return values;
}

Bytes binding_mac(ByteSpan cmk, ByteSpan tlv_with_zero_mac) {
    if (cmk.size() != eap_fast_cmk_size) {
        throw Error(ErrorCode::invalid_key_material,
                    "CMK must be 20 bytes");
    }
    const Bytes full_mac = crypto::hmac_sha256(cmk, tlv_with_zero_mac);
    return Bytes(full_mac.begin(), full_mac.begin() + eap_fast_cmk_size);
}

Bytes build_binding(std::uint8_t version, std::uint8_t received_version,
                    std::uint8_t subtype, ByteSpan nonce, ByteSpan cmk) {
    if (nonce.size() != crypto_binding_nonce_size) {
        throw Error(ErrorCode::invalid_crypto_binding,
                    "Crypto-Binding nonce must be 32 bytes");
    }

    Bytes body;
    body.reserve(binding_body_size);
    body.push_back(version);
    body.push_back(0);
    body.push_back(received_version);
    body.push_back(subtype);
    body.insert(body.end(), nonce.data(), nonce.data() + nonce.size());
    body.resize(binding_body_size, 0);

    Bytes result = tlv::encode(
        static_cast<std::uint16_t>(tlv::Type::crypto_binding), body, true);
    if (result.size() != crypto_binding_tlv_size) {
        throw Error(ErrorCode::invalid_crypto_binding,
                    "Crypto-Binding TLV has an invalid size");
    }

    const Bytes mac = binding_mac(cmk, result);
    std::copy(mac.begin(), mac.end(), result.begin() + mac_offset);
    return result;
}

BindingBody parse_binding(ByteSpan encoded_tlv) {
    const auto values = tlv::parse(
        encoded_tlv,
        {static_cast<std::uint16_t>(tlv::Type::crypto_binding)});
    if (values.size() != 1 ||
        values[0].type !=
            static_cast<std::uint16_t>(tlv::Type::crypto_binding)) {
        throw Error(ErrorCode::invalid_crypto_binding,
                    "payload must contain one Crypto-Binding TLV");
    }
    if (!values[0].mandatory) {
        throw Error(ErrorCode::invalid_crypto_binding,
                    "Crypto-Binding TLV must have the M bit set");
    }
    if (values[0].value.size() != binding_body_size) {
        throw Error(ErrorCode::invalid_crypto_binding,
                    "Crypto-Binding TLV length must be 56");
    }

    BindingBody body;
    body.version = values[0].value[0];
    body.reserved = values[0].value[1];
    body.received_version = values[0].value[2];
    body.subtype = values[0].value[3];
    body.nonce.assign(values[0].value.begin() + 4,
                      values[0].value.begin() + 36);
    body.compound_mac.assign(values[0].value.begin() + 36,
                             values[0].value.end());
    return body;
}

void verify_binding_mac(ByteSpan encoded_tlv, const BindingBody& body,
                        ByteSpan cmk) {
    if (cmk.size() != eap_fast_cmk_size) {
        throw Error(ErrorCode::invalid_key_material,
                    "CMK must be 20 bytes");
    }

    Bytes zeroed(encoded_tlv.data(), encoded_tlv.data() + encoded_tlv.size());
    std::fill(zeroed.begin() + mac_offset, zeroed.end(), 0);
    const Bytes expected = binding_mac(cmk, zeroed);
    if (!constant_time_equal(expected, body.compound_mac)) {
        throw Error(ErrorCode::invalid_crypto_binding,
                    "Crypto-Binding Compound MAC is invalid");
    }
}

Bytes find_single_crypto_binding(ByteSpan protected_payload) {
    const auto values = tlv::parse(protected_payload, protocol_known_types());
    const Bytes* found = nullptr;
    for (const auto& value : values) {
        if (value.type ==
            static_cast<std::uint16_t>(tlv::Type::crypto_binding)) {
            if (found != nullptr) {
                throw Error(ErrorCode::invalid_crypto_binding,
                            "multiple Crypto-Binding TLVs are not allowed");
            }
            if (!value.mandatory) {
                throw Error(ErrorCode::invalid_crypto_binding,
                            "Crypto-Binding TLV must have the M bit set");
            }
            found = &value.value;
        }
    }

    if (found == nullptr) {
        throw Error(ErrorCode::crypto_binding_missing,
                    "Crypto-Binding TLV is required");
    }

    // Re-encode exactly one TLV so the Compound MAC is computed over the
    // canonical on-wire bytes even when the input had adjacent TLVs.
    return tlv::encode(
        static_cast<std::uint16_t>(tlv::Type::crypto_binding), *found, true);
}

}  // namespace

CompoundKeys derive_compound_keys(ByteSpan session_key_seed,
                                  const std::vector<Bytes>& inner_msks) {
    if (session_key_seed.size() != eap_fast_simck_size) {
        throw Error(ErrorCode::invalid_key_material,
                    "session_key_seed must be 40 bytes");
    }
    if (inner_msks.empty()) {
        throw Error(ErrorCode::invalid_key_material,
                    "at least one inner method MSK is required");
    }

    Bytes simck(session_key_seed.data(),
                session_key_seed.data() + session_key_seed.size());
    Bytes cmk;
    for (const auto& inner_msk : inner_msks) {
        if (inner_msk.empty()) {
            throw Error(ErrorCode::invalid_key_material,
                        "inner method MSK must not be empty");
        }
        Bytes imck = crypto::t_prf_sha256(
            simck, ByteSpan("Inner Methods Compound Keys"),
            ByteSpan(inner_msk), 60);
        simck.assign(imck.begin(), imck.begin() + eap_fast_simck_size);
        cmk.assign(imck.begin() + eap_fast_simck_size, imck.end());
        secure_wipe(imck);
    }

    if (cmk.size() != eap_fast_cmk_size) {
        throw Error(ErrorCode::invalid_key_material,
                    "CMK derivation produced an invalid length");
    }
    return CompoundKeys{std::move(simck), std::move(cmk)};
}

Bytes make_crypto_binding_response(ByteSpan request_tlv, ByteSpan cmk) {
    const BindingBody request = parse_binding(request_tlv);
    if (request.version != crypto_binding_version) {
        throw Error(ErrorCode::invalid_crypto_binding,
                    "unsupported Crypto-Binding version");
    }
    if (request.reserved != 0) {
        throw Error(ErrorCode::invalid_crypto_binding,
                    "Crypto-Binding reserved byte must be zero");
    }
    if (request.subtype != subtype_request) {
        throw Error(ErrorCode::invalid_crypto_binding,
                    "expected a Crypto-Binding Request");
    }
    if ((request.nonce.back() & 1U) != 0) {
        throw Error(ErrorCode::invalid_crypto_binding,
                    "request nonce least significant bit must be zero");
    }
    verify_binding_mac(request_tlv, request, cmk);

    Bytes response_nonce = request.nonce;
    response_nonce.back() =
        static_cast<std::uint8_t>(response_nonce.back() | 1U);
    return build_binding(request.version, request.version, subtype_response,
                         response_nonce, cmk);
}

struct CryptoBindingServer::Impl {
    enum class State { idle, awaiting_response, verified, failed };

    Impl(Bytes session_id_value, Bytes session_key_seed_value,
         std::uint8_t peer_version_value)
        : session_id(std::move(session_id_value)),
          session_key_seed(std::move(session_key_seed_value)),
          peer_version(peer_version_value) {}

    ~Impl() {
        secure_wipe(session_key_seed);
        secure_wipe(pending_nonce);
        secure_wipe(pending_cmk);
        secure_wipe(keys.simck);
        secure_wipe(keys.cmk);
    }

    Bytes session_id;
    Bytes session_key_seed;
    std::uint8_t peer_version = 1;
    State state = State::idle;
    Bytes request;
    Bytes pending_nonce;
    Bytes pending_cmk;
    CompoundKeys keys;
    std::uint32_t derivation_counter = 0;
};

CryptoBindingServer::CryptoBindingServer(Bytes session_id,
                                         Bytes session_key_seed,
                                         std::uint8_t peer_version)
    : impl_(std::unique_ptr<Impl>(new Impl(
          std::move(session_id), std::move(session_key_seed), peer_version))) {
    if (impl_->session_id.empty()) {
        throw Error(ErrorCode::invalid_argument,
                    "EAP Session-Id must not be empty");
    }
    if (impl_->session_key_seed.size() != eap_fast_simck_size) {
        throw Error(ErrorCode::invalid_key_material,
                    "session_key_seed must be 40 bytes");
    }
}

CryptoBindingServer::~CryptoBindingServer() = default;

CryptoBindingServer::CryptoBindingServer(CryptoBindingServer&& other) noexcept
    : impl_(std::move(other.impl_)) {}

CryptoBindingServer& CryptoBindingServer::operator=(
    CryptoBindingServer&& other) noexcept {
    if (this != &other) {
        impl_ = std::move(other.impl_);
    }
    return *this;
}

Bytes CryptoBindingServer::begin(const std::vector<Bytes>& inner_msks) {
    if (impl_ == nullptr) {
        throw Error(ErrorCode::unexpected_state,
                    "Crypto-Binding server was moved from");
    }
    if (impl_->state != Impl::State::idle) {
        throw Error(ErrorCode::unexpected_state,
                    "Crypto-Binding request can only be created once");
    }

    impl_->keys = derive_compound_keys(ByteSpan(impl_->session_key_seed),
                                       inner_msks);
    impl_->pending_cmk = impl_->keys.cmk;

    Bytes counter_bytes;
    append_u32_be(counter_bytes, impl_->derivation_counter++);
    const Bytes nonce_material = concat(
        {ByteSpan("EAP-FAST Crypto-Binding nonce"), ByteSpan(impl_->session_id),
         ByteSpan(counter_bytes), ByteSpan(impl_->session_key_seed)});
    const Bytes nonce_hash =
        crypto::hmac_sha256(ByteSpan(impl_->session_key_seed), nonce_material);
    impl_->pending_nonce.assign(nonce_hash.begin(),
                                nonce_hash.begin() + crypto_binding_nonce_size);
    impl_->pending_nonce.back() =
        static_cast<std::uint8_t>(impl_->pending_nonce.back() & 0xfeU);

    impl_->request = build_binding(crypto_binding_version, impl_->peer_version,
                                   subtype_request,
                                   ByteSpan(impl_->pending_nonce),
                                   ByteSpan(impl_->pending_cmk));
    impl_->state = Impl::State::awaiting_response;
    return impl_->request;
}

void CryptoBindingServer::verify_response(ByteSpan protected_tlv_payload) {
    if (impl_ == nullptr) {
        throw Error(ErrorCode::unexpected_state,
                    "Crypto-Binding server was moved from");
    }
    if (impl_->state == Impl::State::verified) {
        throw Error(ErrorCode::crypto_binding_replay,
                    "Crypto-Binding response was already consumed");
    }
    if (impl_->state != Impl::State::awaiting_response) {
        throw Error(ErrorCode::unexpected_state,
                    "no Crypto-Binding request is pending");
    }

    try {
        const Bytes encoded = find_single_crypto_binding(protected_tlv_payload);
        const BindingBody response = parse_binding(ByteSpan(encoded));

        if (response.version != crypto_binding_version) {
            throw Error(ErrorCode::invalid_crypto_binding,
                        "unsupported Crypto-Binding version");
        }
        if (response.reserved != 0) {
            throw Error(ErrorCode::invalid_crypto_binding,
                        "Crypto-Binding reserved byte must be zero");
        }
        if (response.received_version != impl_->request[4]) {
            throw Error(ErrorCode::invalid_crypto_binding,
                        "received version does not match the request");
        }
        if (response.subtype != subtype_response) {
            throw Error(ErrorCode::invalid_crypto_binding,
                        "expected a Crypto-Binding Response");
        }

        Bytes expected_nonce = impl_->pending_nonce;
        expected_nonce.back() =
            static_cast<std::uint8_t>(expected_nonce.back() | 1U);
        if (!constant_time_equal(response.nonce, expected_nonce)) {
            throw Error(ErrorCode::invalid_crypto_binding,
                        "Crypto-Binding response nonce does not match");
        }

        verify_binding_mac(ByteSpan(encoded), response,
                           ByteSpan(impl_->pending_cmk));
        impl_->state = Impl::State::verified;
        secure_wipe(impl_->pending_nonce);
        secure_wipe(impl_->pending_cmk);
    } catch (...) {
        impl_->state = Impl::State::failed;
        throw;
    }
}

bool CryptoBindingServer::is_verified() const noexcept {
    return impl_ != nullptr && impl_->state == Impl::State::verified;
}

const Bytes& CryptoBindingServer::session_id() const noexcept {
    static const Bytes empty;
    return impl_ == nullptr ? empty : impl_->session_id;
}

const CompoundKeys& CryptoBindingServer::keys() const noexcept {
    static const CompoundKeys empty;
    return impl_ == nullptr ? empty : impl_->keys;
}

const Bytes& CryptoBindingServer::request_tlv() const noexcept {
    static const Bytes empty;
    return impl_ == nullptr ? empty : impl_->request;
}

}  // namespace eapfast
