#pragma once

#include "eap_aka_prime/challenge_guard.hpp"

#include <functional>
#include <optional>

namespace eapaka {

using RandomBytesFn = std::function<Status(FixedBytes<16>& random)>;

struct GatewayConfig {
    KdfPolicy kdf;
    unsigned sqn_index_bits = kDefaultSqnIndexBits;
    std::uint64_t sqn_delta = kDefaultSqnDelta;
    std::size_t max_resyncs = 2;
    bool auto_issue_challenge_after_resync = false;
};

struct GatewayCallbacks {
    HmacSha256Fn hmac;
    MilenageChallengeFn milenage;
    MilenageResyncFn verify_auts;
    RandomBytesFn random_bytes;
};

struct ChallengeCreationRequest {
    FixedBytes<16> rand{};
    std::uint64_t sqn48 = 0;
    std::uint16_t amf = 0x8000;
    std::string identity;
};

enum class GatewayState {
    Created,
    ChallengePending,
    ResyncPending,
    Authenticated,
    Failed,
};

struct GatewayReply {
    Status status;
    Bytes frame;
    bool challenge_issued = false;
    bool authentication_succeeded = false;
    std::optional<KeyMaterial> keys;
    std::optional<SqnComponents> recovered_sqn;
    std::uint16_t client_error_code = 0;
    std::uint16_t notification_code = 0;
    std::size_t resync_count = 0;
};

class GatewayAuthenticator {
public:
    GatewayAuthenticator(GatewayConfig config, GatewayCallbacks callbacks);

    void set_identity(std::string identity);
    const std::string& identity() const { return identity_; }

    Status create_challenge(Byte identifier, const ChallengeCreationRequest& request,
                            Bytes& outbound);
    Status handle_frame(ByteView wire, GatewayReply& reply);

    GatewayState state() const { return state_; }
    std::size_t resync_count() const { return resync_budget_.used(); }
    const SqnWindow& sqn_window() const { return sqn_window_; }
    const std::optional<KeyMaterial>& session_keys() const { return session_keys_; }
    Byte pending_identifier() const { return pending_identifier_; }

private:
    struct PendingChallenge {
        Byte identifier = 0;
        FixedBytes<16> rand{};
        Bytes autn;
        Bytes network_name;
        std::vector<std::uint16_t> kdf_bid;
        std::uint16_t selected_kdf = 1;
        std::string identity;
        KeyMaterial keys;
        Bytes expected_res;
        std::uint64_t sqn48 = 0;
        std::uint16_t amf = 0x8000;
    };

    Status issue_challenge_locked(Byte identifier, const ChallengeCreationRequest& request,
                                 Bytes& outbound);
    Status handle_challenge_response(const ParsedFrame& frame, GatewayReply& reply);
    Status handle_sync_failure(const ParsedFrame& frame, GatewayReply& reply);
    Status handle_identity_response(const ParsedFrame& frame, GatewayReply& reply);
    Status handle_notification(const ParsedFrame& frame, GatewayReply& reply);
    Status handle_client_error(const ParsedFrame& frame, GatewayReply& reply);
    Status verify_res_attribute(const Attribute& attribute, const Bytes& expected_res) const;
    Status issue_next_resync_challenge(const SqnComponents& recovered, GatewayReply& reply);
    void fail(Status status, GatewayReply& reply);

    GatewayConfig config_;
    GatewayCallbacks callbacks_;
    std::string identity_;
    SqnWindow sqn_window_;
    ResyncBudget resync_budget_;
    GatewayState state_ = GatewayState::Created;
    Byte pending_identifier_ = 0;
    bool has_pending_ = false;
    PendingChallenge pending_;
    std::optional<KeyMaterial> session_keys_;
};

}  // namespace eapaka
