#pragma once

#include <memory>

#include "dlms/auth/association.hpp"
#include "dlms/auth/crypto.hpp"
#include "dlms/auth/ic_store.hpp"
#include "dlms/auth/security.hpp"

namespace dlms {
namespace auth {

enum class SessionRole {
    Client,
    Server
};

enum class SessionPhase {
    Uninitialized,
    ClientAwaitingAare,
    ServerAwaitingPass3,
    ClientAwaitingPass4,
    ServerAwaitingPass4,
    Authenticated,
    Failed
};

enum class Direction {
    ClientToServer,
    ServerToClient
};

enum class FrameAdmission {
    DataAccess,
    AuthenticationExchange
};

struct SessionConfig {
    SessionRole role = SessionRole::Client;
    SystemTitle client_system_title;
    SystemTitle server_system_title;
    SecuritySuite suite = SecuritySuite::Suite0;
    Bytes encryption_key;
    Bytes authentication_key;
    AesGcmOpenFunction open_gcm;
    GmacFunction compute_gmac;
    std::shared_ptr<InvocationCounterStore> counter_store;
    SecurityPolicy security_policy;
    AssociationPolicy association_policy;
    bool enforce_configured_titles = true;
};

struct AcceptedProtectedFrame {
    std::uint8_t tag = 0;
    SecurityControl control;
    std::uint32_t invocation_counter = 0;
    Bytes plaintext;
    ProtectedServiceClass service = ProtectedServiceClass::Unknown;
};

Bytes build_authentication_proof_input(std::uint8_t raw_security_control,
                                       std::uint32_t invocation_counter,
                                       const Bytes& challenge);

class HlsGmacSession {
public:
    explicit HlsGmacSession(SessionConfig config);

    Status configuration_status() const { return configuration_status_; }

    SessionRole role() const noexcept { return config_.role; }
    SessionPhase phase() const noexcept { return phase_; }
    bool is_authenticated() const noexcept { return phase_ == SessionPhase::Authenticated; }
    bool both_proofs_verified() const noexcept {
        return client_proof_verified_ && server_proof_verified_;
    }
    bool client_proof_verified() const noexcept { return client_proof_verified_; }
    bool server_proof_verified() const noexcept { return server_proof_verified_; }

    const SystemTitle& client_system_title() const noexcept {
        return config_.client_system_title;
    }
    const SystemTitle& server_system_title() const noexcept {
        return config_.server_system_title;
    }

    // Client-side Pass 1.
    Result<Bytes> create_client_aarq(const Bytes& cto_s);

    // Client-side Pass 2.
    Result<Bytes> accept_server_aare(const Bytes& aare);

    // Client-side Pass 3.
    Result<Tag12> create_client_pass3(std::uint8_t raw_security_control,
                                      std::uint32_t invocation_counter);

    // Client-side Pass 4.
    Status accept_server_pass4(const Tag12& proof, std::uint8_t raw_security_control,
                               std::uint32_t invocation_counter);

    // Server-side Pass 1 and Pass 2.
    Result<Bytes> accept_client_aarq(const Bytes& aarq, const Bytes& sto_c);

    // Server-side Pass 3.
    Status accept_client_pass3(const Tag12& proof,
                               std::uint8_t raw_security_control,
                               std::uint32_t invocation_counter);

    // Server-side Pass 4.
    Result<Tag12> create_server_pass4(std::uint8_t raw_security_control,
                                      std::uint32_t invocation_counter);

    // Verifies crypto, policy, title binding and IC monotonicity. DataAccess
    // remains blocked until both Pass 3 and Pass 4 are verified. Authentication
    // exchange frames must subsequently go through accept_client_pass3() or
    // accept_server_pass4() so the IC is committed only after proof verification.
    Result<AcceptedProtectedFrame> accept_protected_frame(
        const Bytes& frame, Direction direction,
        FrameAdmission admission = FrameAdmission::DataAccess);

private:
    Status require_configured() const;
    Status require_role(SessionRole expected) const;
    Status validate_direction_titles(Direction direction, SystemTitle& sender,
                                     SystemTitle& receiver) const;
    InvocationCounterKey counter_key(Direction direction) const;
    Result<SecurityControl> decode_and_enforce_control(
        std::uint8_t raw_security_control) const;
    Result<Tag12> compute_proof(const Bytes& challenge,
                                std::uint8_t raw_security_control,
                                std::uint32_t invocation_counter) const;
    Status verify_proof(const Tag12& proof, const Bytes& challenge,
                        std::uint8_t raw_security_control,
                        std::uint32_t invocation_counter, Direction direction);
    Status commit_counter(Direction direction, std::uint32_t invocation_counter);
    Status fail(Status status);

    SessionConfig config_;
    Status configuration_status_;
    std::shared_ptr<InvocationCounterStore> counter_store_;
    SessionPhase phase_ = SessionPhase::Uninitialized;
    Bytes cto_s_;
    Bytes sto_c_;
    bool client_proof_verified_ = false;
    bool server_proof_verified_ = false;
};

}  // namespace auth
}  // namespace dlms
