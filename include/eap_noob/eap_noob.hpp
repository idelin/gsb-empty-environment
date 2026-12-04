#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace eap_noob {

using Bytes = std::vector<std::uint8_t>;

namespace json {
class JsonDocument;
}

enum class ErrorCode {
    Ok = 0,
    InvalidJson,
    DuplicateField,
    MissingField,
    InvalidField,
    InvalidType,
    UnexpectedStage,
    PeerIdMismatch,
    RealmMismatch,
    DirectionViolation,
    OobVerificationFailed,
    MacVerificationFailed,
    SuiteDowngrade,
    KeyExchangeFailed,
    InvalidLength,
    Base64Error,
    StateClosed,
    LimitExceeded,
    CallbackError,
    UnsupportedProfile
};

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string detail;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
    static Status success();
    static Status failure(ErrorCode code, std::string detail);
};

template <typename T>
struct Result {
    Status status;
    T value{};

    bool ok() const noexcept { return status.ok(); }
    explicit operator bool() const noexcept { return status.ok(); }
};

enum class RfcMessageType : int {
    Error = 0,
    CommonDiscovery = 1,
    InitialNegotiation = 2,
    InitialKeyExchange = 3,
    Waiting = 4,
    CompletionNoobId = 5,
    CompletionMac = 6,
    ReconnectNegotiation = 7,
    ReconnectKeyExchange = 8,
    ReconnectMac = 9
};

// Gateway-facing stage codes used by the task statement. The cryptographic
// construction follows RFC 9140's 17-element canonical JSON arrays.
enum class GatewayMessageType : int {
    InitialCommon = 1,
    InitialExchange = 2,
    WaitingProbe = 3,
    Completion = 4,
    ReconnectNegotiation = 5,
    ReconnectKeyExchange = 6,
    ReconnectCompletion = 7
};

enum class PeerState : int {
    Unregistered = 0,
    WaitingForOob = 1,
    OobReceived = 2,
    Reconnecting = 3,
    Registered = 4
};

enum class OobDirection : int {
    PeerToServer = 1,
    ServerToPeer = 2
};

enum class Cryptosuite : int {
    Reserved = 0,
    X25519Sha256 = 1,
    P256Sha256 = 2
};

enum class TypeNumbering {
    GatewayStage,
    Rfc9140
};

struct KeyExchangeRequest {
    int cryptosuite = static_cast<int>(Cryptosuite::P256Sha256);
    int keying_mode = 0;
    std::string peer_id;
    std::string realm;
    std::string server_public_raw_json;
    std::string peer_public_raw_json;
    Bytes server_nonce;
    Bytes peer_nonce;
    bool reconnect = false;
};

using KeyExchangeCallback =
    std::function<Result<Bytes>(const KeyExchangeRequest& request)>;

struct ServerConfig {
    std::string realm = "noob@eap-noob.arpa";
    std::vector<int> supported_versions = {1};
    std::vector<int> supported_suites = {
        static_cast<int>(Cryptosuite::X25519Sha256),
        static_cast<int>(Cryptosuite::P256Sha256)};
    int supported_directions = 3;
    std::string server_info_raw_json =
        R"({"name":"Pair-wise EAP-NOOB gateway","ServerUrl":"https://gateway.example.invalid/eap-noob/oob"})";
    std::string server_public_raw_json =
        R"({"kty":"OKP","crv":"X25519","x":"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"})";
    std::string server_reconnect_public_raw_json =
        R"({"kty":"OKP","crv":"X25519","x":"BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB"})";
    Bytes server_nonce;
    Bytes server_reconnect_nonce;
    KeyExchangeCallback ecdh;
    TypeNumbering type_numbering = TypeNumbering::GatewayStage;
    std::size_t max_json_bytes = 128U * 1024U;
    std::size_t max_json_depth = 64U;
    int minimum_suite_rank = 100;
};

struct OobMessage {
    std::string peer_id;
    std::string noob_base64url;
    std::string hoob_base64url;
    int direction = static_cast<int>(OobDirection::PeerToServer);

    static Result<OobMessage> fromJson(const std::string& json);
    static Result<OobMessage> fromUrlQuery(const std::string& url_or_query);
};

struct KeyMaterial {
    Bytes msk;
    Bytes emsk;
    Bytes amsk;
    Bytes method_id;
    Bytes kms;
    Bytes kmp;
    Bytes kz;
    Bytes transcript;
};

struct PersistentAssociation {
    std::string peer_id;
    std::string realm;
    int cryptosuite = static_cast<int>(Cryptosuite::P256Sha256);
    int suite_rank = 100;
    Bytes kz;
    PeerState state = PeerState::Registered;
    std::string peer_info_raw_json;
    std::string nai;
};

struct MessageResult {
    Status status;
    std::string response_json;
    std::string error_code;
    bool authenticated = false;
    KeyMaterial keys;
    PersistentAssociation association;

    bool ok() const noexcept { return status.ok(); }
};

Bytes sha256(const Bytes& data);
Bytes sha256(std::string_view data);
Bytes hmacSha256(const Bytes& key, const Bytes& message);
Bytes hmacSha256(std::string_view key, std::string_view message);
bool constantTimeEqual(const Bytes& left, const Bytes& right);
bool constantTimeEqual(std::string_view left, std::string_view right);
std::string base64UrlEncode(const Bytes& data);
Result<Bytes> base64UrlDecode(std::string_view text);
Bytes randomBytes(std::size_t length);
int cryptosuiteRank(int suite);
bool isSupportedCryptosuite(int suite);

struct CanonicalTranscript {
    int direction_first = 1;
    std::string vers_raw = "[1]";
    std::string verp_raw = "1";
    std::string peer_id_raw = R"("peer-id")";
    std::string cryptosuites_raw = "[1,2]";
    std::string dirs_raw = "3";
    std::string server_info_raw = "{}";
    std::string cryptosuitep_raw = "2";
    std::string dirp_raw = "3";
    std::string nai_raw = R"("noob@eap-noob.arpa")";
    std::string peer_info_raw = "{}";
    std::string keying_mode_raw = "0";
    std::string public_server_raw = R"({})";
    std::string nonce_server_raw = R"("")";
    std::string public_peer_raw = R"({})";
    std::string nonce_peer_raw = R"("")";
    std::string noob_raw = R"("")";
};

std::string canonicalJsonArray(const CanonicalTranscript& transcript);
Bytes computeHoob(const CanonicalTranscript& transcript);
Bytes computeNoobId(const Bytes& noob);
Bytes computeMac(const Bytes& key, const CanonicalTranscript& transcript);
Result<KeyMaterial> deriveKeyMaterial(const Bytes& shared_secret,
                                     const CanonicalTranscript& transcript,
                                     int cryptosuite);
bool verifyTruncatedTag(const Bytes& expected,
                        std::string_view received_base64url,
                        std::size_t truncated_length);

class ServerSession {
public:
    explicit ServerSession(ServerConfig config);
    ServerSession(ServerConfig config, PersistentAssociation association);

    const ServerConfig& config() const noexcept;
    PeerState peerState() const noexcept;
    const CanonicalTranscript& transcript() const noexcept;
    const PersistentAssociation& association() const;

    MessageResult handleJson(const std::string& payload);

    Status submitOob(const OobMessage& oob);
    Status submitOobJson(const std::string& payload);
    Status submitOobUrl(const std::string& url_or_query);

    Result<Bytes> computeExpectedMacp() const;
    Result<Bytes> computeExpectedMacs() const;
    Result<Bytes> computeExpectedReconnectMacp() const;
    Result<Bytes> computeExpectedReconnectMacs() const;

    const KeyMaterial& completedKeys() const;
    const PersistentAssociation& completedAssociation() const;

private:
    struct SessionState {
        PeerState peer = PeerState::Unregistered;
        int gateway_stage = 0;
        bool initial_common_seen = false;
        bool initial_exchange_seen = false;
        bool waiting_seen = false;
        bool oob_received = false;
        bool completion_seen = false;
        bool reconnect_negotiation_seen = false;
        bool reconnect_key_exchange_seen = false;
        bool reconnect_completion_seen = false;
        bool completed = false;
        bool reconnect_completed = false;
        int reconnect_keying_mode = 2;
        int reconnect_suite = 0;
    };

    MessageResult dispatchGateway(const json::JsonDocument& document);
    MessageResult dispatchRfc(const json::JsonDocument& document);

    MessageResult handleGatewayType1(const json::JsonDocument& document);
    MessageResult handleGatewayType2(const json::JsonDocument& document);
    MessageResult handleGatewayType3(const json::JsonDocument& document);
    MessageResult handleGatewayType4(const json::JsonDocument& document);
    MessageResult handleGatewayType5(const json::JsonDocument& document);
    MessageResult handleGatewayType6(const json::JsonDocument& document);
    MessageResult handleGatewayType7(const json::JsonDocument& document);

    MessageResult handleRfcType1(const json::JsonDocument& document);
    MessageResult handleRfcType2(const json::JsonDocument& document);
    MessageResult handleRfcType3(const json::JsonDocument& document);
    MessageResult handleRfcType4(const json::JsonDocument& document);
    MessageResult handleRfcType5(const json::JsonDocument& document);
    MessageResult handleRfcType6(const json::JsonDocument& document);
    MessageResult handleRfcType7(const json::JsonDocument& document);
    MessageResult handleRfcType8(const json::JsonDocument& document);
    MessageResult handleRfcType9(const json::JsonDocument& document);

    Status initializeServerNonces();
    Status validateCommonIdentity(const json::JsonDocument& document,
                                  bool allow_missing_peer_id);
    Status applyNegotiation(const json::JsonDocument& document,
                            bool reconnect, int previous_suite);
    Status applyInitialKeyShare(const json::JsonDocument& document,
                                bool reconnect);
    Status ensureOobFingerprint(const OobMessage& oob);
    Status deriveInitialKeysIfNeeded();
    Status deriveReconnectKeysIfNeeded();
    std::string makeServerJson(int type, const std::string& extra_json) const;
    MessageResult failure(ErrorCode code, const std::string& detail,
                          const std::string& error_code = "4001") const;

    ServerConfig config_;
    SessionState state_;
    CanonicalTranscript transcript_;
    PersistentAssociation persisted_;
    bool has_persisted_ = false;
    KeyMaterial initial_keys_;
    KeyMaterial reconnect_keys_;
    bool initial_keys_ready_ = false;
    bool reconnect_keys_ready_ = false;
    Bytes expected_hoob_;
    bool hoob_verified_ = false;
    std::string last_received_macp_;
    std::string last_received_macp2_;
};

class AssociationRegistry {
public:
    bool put(PersistentAssociation association);
    const PersistentAssociation* find(const std::string& peer_id) const;
    bool erase(const std::string& peer_id);
    std::size_t size() const noexcept;

private:
    std::vector<PersistentAssociation> associations_;
};

}  // namespace eap_noob
