#include "gpsk/gpsk.h"

#include <algorithm>
#include <cstring>
#include <random>

namespace gpsk {
namespace {

bool default_random(std::uint8_t* out, std::size_t len) {
    try {
        std::random_device random;
        for (std::size_t i = 0; i < len; ++i) {
            out[i] = static_cast<std::uint8_t>(random() & 0xffU);
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool contains_suite(const std::vector<CipherSuite>& suites,
                    const CipherSuite& suite) {
    return std::find(suites.begin(), suites.end(), suite) != suites.end();
}

void put_u16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffU));
    out.push_back(static_cast<std::uint8_t>(value & 0xffU));
}

bool bytes_equal(const Bytes& a, const Bytes& b) {
    if (a.size() != b.size()) {
        return false;
    }
    return constant_time_equal(a.data(), b.data(), a.size());
}

bool nonce_equal(const std::array<std::uint8_t, kRandLen>& a,
                 const std::array<std::uint8_t, kRandLen>& b) {
    return constant_time_equal(a.data(), b.data(), a.size());
}

Error derive_error(Error error) {
    return error == Error::UnsupportedCiphersuite
               ? Error::UnsupportedCiphersuite
               : error;
}

} // namespace

void SessionKeys::clear() noexcept {
    secure_zero(mk.data(), mk.size());
    secure_zero(sk.data(), sk.size());
    secure_zero(pk.data(), pk.size());
    secure_zero(msk.data(), msk.size());
    secure_zero(emsk.data(), emsk.size());
}

Result<SessionKeys> derive_keys(
    const Bytes& psk,
    const CipherSuite& csuite_sel,
    const std::array<std::uint8_t, kRandLen>& rand_client,
    const Bytes& id_client,
    const std::array<std::uint8_t, kRandLen>& rand_server,
    const Bytes& id_server) {
    if (!ciphersuite_supported(csuite_sel)) {
        return Result<SessionKeys>::failure(Error::UnsupportedCiphersuite);
    }
    if (psk.size() < kKeyLen || id_client.empty() || id_server.empty()) {
        return Result<SessionKeys>::failure(Error::InvalidConfiguration);
    }
    if (psk.size() > 0xffffU) {
        return Result<SessionKeys>::failure(Error::LengthOverflow);
    }

    Bytes input;
    input.reserve(2 * kRandLen + id_client.size() + id_server.size());
    input.insert(input.end(), rand_client.begin(), rand_client.end());
    input.insert(input.end(), id_client.begin(), id_client.end());
    input.insert(input.end(), rand_server.begin(), rand_server.end());
    input.insert(input.end(), id_server.begin(), id_server.end());

    Bytes seed;
    seed.reserve(2 + psk.size() + 6 + input.size());
    put_u16(seed, static_cast<std::uint16_t>(psk.size()));
    seed.insert(seed.end(), psk.begin(), psk.end());
    const Bytes suite = encode_ciphersuite(csuite_sel);
    seed.insert(seed.end(), suite.begin(), suite.end());
    seed.insert(seed.end(), input.begin(), input.end());

    Bytes mk_bytes = gkdf_128(
        psk.data(), seed.data(), seed.size(), kKeyLen);
    if (mk_bytes.size() != kKeyLen) {
        secure_zero(seed.data(), seed.size());
        secure_zero(input.data(), input.size());
        secure_zero(mk_bytes.data(), mk_bytes.size());
        return Result<SessionKeys>::failure(Error::CryptoFailure);
    }

    Bytes expanded = gkdf_128(
        mk_bytes.data(), input.data(), input.size(), 2 * 64 + 2 * kKeyLen);
    if (expanded.size() != 2 * 64 + 2 * kKeyLen) {
        secure_zero(seed.data(), seed.size());
        secure_zero(input.data(), input.size());
        secure_zero(mk_bytes.data(), mk_bytes.size());
        secure_zero(expanded.data(), expanded.size());
        return Result<SessionKeys>::failure(Error::CryptoFailure);
    }

    SessionKeys keys;
    std::memcpy(keys.mk.data(), mk_bytes.data(), kKeyLen);
    std::memcpy(keys.msk.data(), expanded.data(), kMskLen);
    std::memcpy(keys.emsk.data(), expanded.data() + kMskLen, kEmskLen);
    std::memcpy(keys.sk.data(), expanded.data() + kMskLen + kEmskLen, kKeyLen);
    std::memcpy(keys.pk.data(),
                expanded.data() + kMskLen + kEmskLen + kKeyLen,
                kKeyLen);

    secure_zero(seed.data(), seed.size());
    secure_zero(input.data(), input.size());
    secure_zero(mk_bytes.data(), mk_bytes.size());
    secure_zero(expanded.data(), expanded.size());

    Result<SessionKeys> result = Result<SessionKeys>::success(std::move(keys));
    return result;
}

ServerSession::ServerSession(SessionConfig config)
    : config_(std::move(config)) {}

bool ServerSession::check_config() noexcept {
    if (config_.psk.size() < kKeyLen ||
        config_.psk.size() > 0xffffU ||
        config_.identity.empty() ||
        config_.allowed_suites.empty() ||
        config_.max_payload_len > 0xffffU ||
        (config_.expected_peer_identity.has_value() &&
         config_.expected_peer_identity->empty())) {
        return false;
    }
    return true;
}

bool ServerSession::generate_rand(
    std::array<std::uint8_t, kRandLen>& out) noexcept {
    if (config_.random) {
        return config_.random(out.data(), out.size());
    }
    return default_random(out.data(), out.size());
}

void ServerSession::fail(Error error) noexcept {
    if (keys_derived_) {
        keys_.clear();
        keys_derived_ = false;
    }
    keys_.clear();
    state_ = SessionState::Failed;
    last_error_ = error;
}

Result<Bytes> ServerSession::start() {
    if (state_ != SessionState::Idle) {
        fail(Error::UnexpectedMessage);
        return Result<Bytes>::failure(last_error_);
    }
    if (!check_config()) {
        fail(Error::InvalidConfiguration);
        return Result<Bytes>::failure(last_error_);
    }

    challenge_.id_server = config_.identity;
    challenge_.csuite_list =
        config_.offered_suites.empty() ? config_.allowed_suites
                                       : config_.offered_suites;
    if (challenge_.csuite_list.empty()) {
        fail(Error::InvalidConfiguration);
        return Result<Bytes>::failure(last_error_);
    }
    if (!generate_rand(challenge_.rand_server)) {
        fail(Error::CryptoFailure);
        return Result<Bytes>::failure(last_error_);
    }

    const auto encoded = encode_gpsk1(challenge_);
    if (!encoded) {
        fail(encoded.error);
        return Result<Bytes>::failure(last_error_);
    }

    state_ = SessionState::WaitGpsk2;
    last_error_ = Error::None;
    return encoded;
}

Result<Bytes> ServerSession::handle_gpsk2(const Bytes& packet,
                                          const Bytes& pd_payload_2) {
    if (state_ != SessionState::WaitGpsk2) {
        fail(Error::UnexpectedMessage);
        return Result<Bytes>::failure(last_error_);
    }
    if (!check_config()) {
        fail(Error::InvalidConfiguration);
        return Result<Bytes>::failure(last_error_);
    }

    const auto decoded = decode_gpsk2(packet);
    if (!decoded) {
        fail(decoded.error);
        return Result<Bytes>::failure(last_error_);
    }
    const Gpsk2& message = decoded.value;

    if (message.csuite_list != challenge_.csuite_list) {
        fail(Error::CiphersuiteListMismatch);
        return Result<Bytes>::failure(last_error_);
    }
    if (!bytes_equal(message.id_server, config_.identity)) {
        fail(Error::IdentityMismatch);
        return Result<Bytes>::failure(last_error_);
    }
    if (!nonce_equal(message.rand_server, challenge_.rand_server)) {
        fail(Error::NonceMismatch);
        return Result<Bytes>::failure(last_error_);
    }
    if (config_.expected_peer_identity.has_value() &&
        !bytes_equal(message.id_client, *config_.expected_peer_identity)) {
        fail(Error::IdentityMismatch);
        return Result<Bytes>::failure(last_error_);
    }
    if (!contains_suite(challenge_.csuite_list, message.csuite_sel)) {
        fail(Error::CiphersuiteNotOffered);
        return Result<Bytes>::failure(last_error_);
    }
    if (!contains_suite(config_.allowed_suites, message.csuite_sel)) {
        fail(Error::CiphersuiteNotAllowed);
        return Result<Bytes>::failure(last_error_);
    }
    if (!ciphersuite_supported(message.csuite_sel)) {
        fail(Error::UnsupportedCiphersuite);
        return Result<Bytes>::failure(last_error_);
    }
    if (nonce_equal(message.rand_client, message.rand_server)) {
        fail(Error::RandomReflection);
        return Result<Bytes>::failure(last_error_);
    }
    if (message.pd_payload_1.size() > config_.max_payload_len) {
        fail(Error::PayloadTooLarge);
        return Result<Bytes>::failure(last_error_);
    }
    if (pd_payload_2.size() > config_.max_payload_len) {
        fail(Error::PayloadTooLarge);
        return Result<Bytes>::failure(last_error_);
    }
    if (message.mac_input.empty() ||
        message.mac_server.size() != kMacLen) {
        fail(Error::InvalidMacLength);
        return Result<Bytes>::failure(last_error_);
    }

    const auto derived = derive_keys(config_.psk,
                                     message.csuite_sel,
                                     message.rand_client,
                                     message.id_client,
                                     message.rand_server,
                                     message.id_server);
    if (!derived) {
        fail(derive_error(derived.error));
        return Result<Bytes>::failure(last_error_);
    }
    keys_ = derived.value;
    keys_derived_ = true;

    std::uint8_t mac[kMacLen]{};
    aes_cmac_128(keys_.sk.data(),
                 message.mac_input.data(),
                 message.mac_input.size(),
                 mac);
    const bool mac_ok = constant_time_equal(
        mac, message.mac_server.data(), kMacLen);
    secure_zero(mac, sizeof(mac));
    if (!mac_ok) {
        fail(Error::MacVerificationFailed);
        return Result<Bytes>::failure(last_error_);
    }

    Gpsk3 response;
    response.rand_client = message.rand_client;
    response.rand_server = message.rand_server;
    response.id_server = config_.identity;
    response.csuite_sel = message.csuite_sel;
    response.pd_payload_2 = pd_payload_2;
    const Bytes covered = gpsk3_mac_input(response);
    if (covered.empty()) {
        fail(Error::CryptoFailure);
        return Result<Bytes>::failure(last_error_);
    }
    response.mac_client.resize(kMacLen);
    aes_cmac_128(keys_.sk.data(), covered.data(), covered.size(),
                 response.mac_client.data());

    const auto encoded = encode_gpsk3(response);
    if (!encoded) {
        fail(encoded.error);
        return Result<Bytes>::failure(last_error_);
    }

    selected_ = message.csuite_sel;
    id_client_ = message.id_client;
    received_pd_payload_1_ = message.pd_payload_1;
    state_ = SessionState::WaitGpsk4;
    last_error_ = Error::None;
    return encoded;
}

Status ServerSession::handle_gpsk4(const Bytes& packet) {
    if (state_ != SessionState::WaitGpsk4) {
        fail(Error::UnexpectedMessage);
        return Status::failure(last_error_);
    }

    const std::size_t mac_len = ciphersuite_mac_length(selected_);
    const auto decoded = decode_gpsk4(packet, mac_len);
    if (!decoded) {
        fail(decoded.error);
        return Status::failure(last_error_);
    }
    const Gpsk4& message = decoded.value;

    if (message.pd_payload_3.size() > config_.max_payload_len) {
        fail(Error::PayloadTooLarge);
        return Status::failure(last_error_);
    }
    if (message.mac_client.size() != mac_len || message.mac_input.empty()) {
        fail(Error::InvalidMacLength);
        return Status::failure(last_error_);
    }

    std::uint8_t mac[kMacLen]{};
    aes_cmac_128(keys_.sk.data(),
                 message.mac_input.data(),
                 message.mac_input.size(),
                 mac);
    const bool mac_ok = constant_time_equal(
        mac, message.mac_client.data(), mac_len);
    secure_zero(mac, sizeof(mac));
    if (!mac_ok) {
        fail(Error::MacVerificationFailed);
        return Status::failure(last_error_);
    }

    received_pd_payload_3_ = message.pd_payload_3;
    state_ = SessionState::Completed;
    last_error_ = Error::None;
    return Status::success();
}

ClientSession::ClientSession(SessionConfig config)
    : config_(std::move(config)) {}

bool ClientSession::check_config() noexcept {
    if (config_.psk.size() < kKeyLen ||
        config_.psk.size() > 0xffffU ||
        config_.identity.empty() ||
        config_.allowed_suites.empty() ||
        config_.max_payload_len > 0xffffU ||
        (config_.expected_peer_identity.has_value() &&
         config_.expected_peer_identity->empty())) {
        return false;
    }
    bool supported = false;
    for (const auto& suite : config_.allowed_suites) {
        if (ciphersuite_supported(suite)) {
            supported = true;
            break;
        }
    }
    return supported;
}

bool ClientSession::is_allowed(const CipherSuite& suite) const noexcept {
    return contains_suite(config_.allowed_suites, suite);
}

bool ClientSession::generate_rand(
    std::array<std::uint8_t, kRandLen>& out) noexcept {
    if (config_.random) {
        return config_.random(out.data(), out.size());
    }
    return default_random(out.data(), out.size());
}

void ClientSession::fail(Error error) noexcept {
    if (keys_derived_) {
        keys_.clear();
        keys_derived_ = false;
    }
    keys_.clear();
    state_ = SessionState::Failed;
    last_error_ = error;
}

Result<Bytes> ClientSession::handle_gpsk1(const Bytes& packet,
                                          const Bytes& pd_payload_1) {
    if (state_ != SessionState::Idle) {
        fail(Error::UnexpectedMessage);
        return Result<Bytes>::failure(last_error_);
    }
    if (!check_config()) {
        fail(Error::InvalidConfiguration);
        return Result<Bytes>::failure(last_error_);
    }

    const auto decoded = decode_gpsk1(packet);
    if (!decoded) {
        fail(decoded.error);
        return Result<Bytes>::failure(last_error_);
    }
    const Gpsk1& message = decoded.value;
    if (config_.expected_peer_identity.has_value() &&
        !bytes_equal(message.id_server, *config_.expected_peer_identity)) {
        fail(Error::IdentityMismatch);
        return Result<Bytes>::failure(last_error_);
    }

    bool selected = false;
    for (const auto& suite : message.csuite_list) {
        if (is_allowed(suite) && ciphersuite_supported(suite)) {
            selected_ = suite;
            selected = true;
            break;
        }
    }
    if (!selected) {
        fail(Error::UnsupportedCiphersuite);
        return Result<Bytes>::failure(last_error_);
    }
    if (pd_payload_1.size() > config_.max_payload_len) {
        fail(Error::PayloadTooLarge);
        return Result<Bytes>::failure(last_error_);
    }

    id_server_ = message.id_server;
    rand_server_ = message.rand_server;
    csuite_list_ = message.csuite_list;

    bool generated = false;
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (!generate_rand(rand_client_)) {
            fail(Error::CryptoFailure);
            return Result<Bytes>::failure(last_error_);
        }
        if (!nonce_equal(rand_client_, rand_server_)) {
            generated = true;
            break;
        }
    }
    if (!generated) {
        fail(Error::RandomReflection);
        return Result<Bytes>::failure(last_error_);
    }

    const auto derived = derive_keys(config_.psk,
                                     selected_,
                                     rand_client_,
                                     config_.identity,
                                     rand_server_,
                                     id_server_);
    if (!derived) {
        fail(derive_error(derived.error));
        return Result<Bytes>::failure(last_error_);
    }
    keys_ = derived.value;
    keys_derived_ = true;

    Gpsk2 response;
    response.id_client = config_.identity;
    response.id_server = id_server_;
    response.rand_client = rand_client_;
    response.rand_server = rand_server_;
    response.csuite_list = csuite_list_;
    response.csuite_sel = selected_;
    response.pd_payload_1 = pd_payload_1;
    const Bytes covered = gpsk2_mac_input(response);
    if (covered.empty()) {
        fail(Error::CryptoFailure);
        return Result<Bytes>::failure(last_error_);
    }
    response.mac_server.resize(kMacLen);
    aes_cmac_128(keys_.sk.data(), covered.data(), covered.size(),
                 response.mac_server.data());

    const auto encoded = encode_gpsk2(response);
    if (!encoded) {
        fail(encoded.error);
        return Result<Bytes>::failure(last_error_);
    }

    state_ = SessionState::WaitGpsk3;
    last_error_ = Error::None;
    return encoded;
}

Result<Bytes> ClientSession::handle_gpsk3(const Bytes& packet,
                                          const Bytes& pd_payload_3) {
    if (state_ != SessionState::WaitGpsk3) {
        fail(Error::UnexpectedMessage);
        return Result<Bytes>::failure(last_error_);
    }

    const auto decoded = decode_gpsk3(packet);
    if (!decoded) {
        fail(decoded.error);
        return Result<Bytes>::failure(last_error_);
    }
    const Gpsk3& message = decoded.value;

    if (!nonce_equal(message.rand_client, rand_client_) ||
        !nonce_equal(message.rand_server, rand_server_)) {
        fail(Error::NonceMismatch);
        return Result<Bytes>::failure(last_error_);
    }
    if (!bytes_equal(message.id_server, id_server_)) {
        fail(Error::IdentityMismatch);
        return Result<Bytes>::failure(last_error_);
    }
    if (message.csuite_sel != selected_) {
        fail(Error::CiphersuiteNotOffered);
        return Result<Bytes>::failure(last_error_);
    }
    if (message.pd_payload_2.size() > config_.max_payload_len ||
        pd_payload_3.size() > config_.max_payload_len) {
        fail(Error::PayloadTooLarge);
        return Result<Bytes>::failure(last_error_);
    }
    if (message.mac_input.empty() || message.mac_client.size() != kMacLen) {
        fail(Error::InvalidMacLength);
        return Result<Bytes>::failure(last_error_);
    }

    std::uint8_t mac[kMacLen]{};
    aes_cmac_128(keys_.sk.data(),
                 message.mac_input.data(),
                 message.mac_input.size(),
                 mac);
    const bool mac_ok = constant_time_equal(
        mac, message.mac_client.data(), kMacLen);
    secure_zero(mac, sizeof(mac));
    if (!mac_ok) {
        fail(Error::MacVerificationFailed);
        return Result<Bytes>::failure(last_error_);
    }

    Gpsk4 response;
    response.pd_payload_3 = pd_payload_3;
    const Bytes covered = gpsk4_mac_input(response);
    if (covered.empty()) {
        fail(Error::CryptoFailure);
        return Result<Bytes>::failure(last_error_);
    }
    response.mac_client.resize(kMacLen);
    aes_cmac_128(keys_.sk.data(), covered.data(), covered.size(),
                 response.mac_client.data());

    const auto encoded = encode_gpsk4(response);
    if (!encoded) {
        fail(encoded.error);
        return Result<Bytes>::failure(last_error_);
    }

    received_pd_payload_2_ = message.pd_payload_2;
    state_ = SessionState::Completed;
    last_error_ = Error::None;
    return encoded;
}

} // namespace gpsk
