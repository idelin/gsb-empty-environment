#include "eapfast/session.hpp"

namespace eapfast {

struct EapFastServerSession::Impl {
    Impl(const PacServer& pac_server_value, ByteSpan expected_aid_value,
         std::uint32_t now_value)
        : pac_server(&pac_server_value),
          now_unix(now_value) {
        if (!expected_aid_value.empty()) {
            expected_authority_id.assign(
                expected_aid_value.data(),
                expected_aid_value.data() + expected_aid_value.size());
        }
    }

    ~Impl() {
        secure_wipe(session_key_seed);
        secure_wipe(credential.pac_key);
        secure_wipe(credential.authority_id_info);
    }

    void fail() noexcept { state = SessionState::failed; }

    const PacServer* pac_server;
    Bytes expected_authority_id;
    std::uint32_t now_unix = 0;
    SessionState state = SessionState::start;
    PacCredential credential;
    Bytes session_key_seed;
    Bytes session_id;
    std::unique_ptr<CryptoBindingServer> binding;
};

EapFastServerSession::EapFastServerSession(const PacServer& pac_server,
                                           ByteSpan expected_authority_id,
                                           std::uint32_t now_unix)
    : impl_(new Impl(pac_server, expected_authority_id, now_unix)) {
    if (impl_->expected_authority_id.empty()) {
        throw Error(ErrorCode::invalid_argument,
                    "expected A-ID must not be empty");
    }
}

EapFastServerSession::~EapFastServerSession() = default;

void EapFastServerSession::establish_tunnel(ByteSpan pac_opaque,
                                            ByteSpan session_key_seed,
                                            ByteSpan client_random,
                                            ByteSpan server_random) {
    if (impl_->state != SessionState::start) {
        throw Error(ErrorCode::unexpected_state,
                    "Phase 1 tunnel has already been established");
    }
    if (session_key_seed.size() != eap_fast_simck_size) {
        impl_->fail();
        throw Error(ErrorCode::invalid_key_material,
                    "TLS session_key_seed must be 40 bytes");
    }
    if (client_random.size() != 32 || server_random.size() != 32) {
        impl_->fail();
        throw Error(ErrorCode::invalid_key_material,
                    "TLS client/server randoms must be 32 bytes each");
    }

    try {
        impl_->credential = impl_->pac_server->unseal(
            pac_opaque, ByteSpan(impl_->expected_authority_id), impl_->now_unix);
    } catch (...) {
        impl_->fail();
        throw;
    }

    impl_->session_key_seed.assign(session_key_seed.data(),
                                   session_key_seed.data() +
                                       session_key_seed.size());
    impl_->session_id.clear();
    impl_->session_id.push_back(0x2bU);
    impl_->session_id.insert(impl_->session_id.end(), client_random.data(),
                             client_random.data() + client_random.size());
    impl_->session_id.insert(impl_->session_id.end(), server_random.data(),
                             server_random.data() + server_random.size());
    impl_->state = SessionState::tunnel_established;
}

Bytes EapFastServerSession::inner_authentication_success(
    const std::vector<Bytes>& inner_msks) {
    if (impl_->state != SessionState::tunnel_established) {
        throw Error(ErrorCode::unexpected_state,
                    "inner authentication cannot complete before Phase 1");
    }

    try {
        impl_->binding.reset(new CryptoBindingServer(
            impl_->session_id, impl_->session_key_seed));
        const Bytes request = impl_->binding->begin(inner_msks);
        impl_->state = SessionState::awaiting_crypto_binding;
        return request;
    } catch (...) {
        impl_->fail();
        throw;
    }
}

void EapFastServerSession::complete_with_crypto_binding(
    ByteSpan protected_tlv_payload) {
    if (impl_->state == SessionState::authenticated) {
        throw Error(ErrorCode::crypto_binding_replay,
                    "session is already authenticated");
    }
    if (impl_->state != SessionState::awaiting_crypto_binding) {
        impl_->fail();
        throw Error(ErrorCode::crypto_binding_missing,
                    "inner success requires a Crypto-Binding exchange");
    }

    try {
        impl_->binding->verify_response(protected_tlv_payload);
        impl_->state = SessionState::authenticated;
    } catch (...) {
        impl_->fail();
        throw;
    }
}

SessionState EapFastServerSession::state() const noexcept {
    return impl_->state;
}

bool EapFastServerSession::is_authenticated() const noexcept {
    return impl_->state == SessionState::authenticated;
}

const Bytes& EapFastServerSession::session_id() const noexcept {
    return impl_->session_id;
}

const PacCredential& EapFastServerSession::credential() const {
    if (impl_->state == SessionState::start) {
        throw Error(ErrorCode::unexpected_state,
                    "PAC has not been verified yet");
    }
    return impl_->credential;
}

const CompoundKeys& EapFastServerSession::compound_keys() const {
    if (!is_authenticated()) {
        throw Error(ErrorCode::crypto_binding_missing,
                    "compound keys are available only after Crypto-Binding");
    }
    return impl_->binding->keys();
}

}  // namespace eapfast
