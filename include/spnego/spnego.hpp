#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace spnego {

using Bytes = std::vector<std::uint8_t>;

inline constexpr std::uint8_t kDerTagSequence = 0x30;
inline constexpr std::uint8_t kDerTagOid = 0x06;
inline constexpr std::uint8_t kDerTagEnumerated = 0x0A;
inline constexpr std::uint8_t kDerTagOctetString = 0x04;
inline constexpr std::uint8_t kDerTagBitString = 0x03;
inline constexpr std::uint8_t kDerTagApplication0 = 0x60;
inline constexpr std::uint8_t kDerContext0 = 0xA0;
inline constexpr std::uint8_t kDerContext1 = 0xA1;
inline constexpr std::uint8_t kDerContext2 = 0xA2;
inline constexpr std::uint8_t kDerContext3 = 0xA3;

inline const std::string kSpnegoOidDotted = "1.3.6.1.5.5.2";
inline const std::string kKerberosV5OidDotted = "1.2.840.113554.1.2.2";
inline const std::string kNtlmSspOidDotted = "1.3.6.1.4.1.311.2.2.10";

enum class SpnegoErrorCode {
    None = 0,
    InvalidWireSize,
    InvalidTopLevelTag,
    InvalidGssWrapper,
    MissingSpnegoOid,
    UnexpectedTokenKind,
    InvalidDerLength,
    IndefiniteLengthEncoding,
    NonMinimalLength,
    TruncatedTlv,
    TrailingBytes,
    InvalidTag,
    InvalidOidEncoding,
    EmptyMechTypes,
    DuplicateOid,
    DuplicateContextTag,
    ContextTagOrder,
    InvalidEnumeratedValue,
    InvalidExplicitWrapper,
    MissingRequiredField,
    UnknownMechanism,
    PolicySelectionFailed,
    InvalidState,
    CallbackFailed,
    MissingMechListMic,
    MicVerificationFailed,
    ContradictorySupportedMech,
    DowngradeDetected,
    PeerRejected,
    InvalidConfiguration,
    OutputTooLarge
};

enum class SpnegoStatus {
    NeedMore,
    Completed,
    MalformedMessage,
    ProtocolError,
    DowngradeOrMicFailure,
    CallbackError,
    InvalidConfiguration,
    Failed
};

enum class NegState : std::uint8_t {
    AcceptCompleted = 0,
    AcceptIncomplete = 1,
    Reject = 2,
    RequestMic = 3
};

enum class MechanismStep {
    Continue,
    Complete,
    Failed
};

struct Oid {
    std::string dotted;
    Bytes content;
    Bytes tlv;

    bool operator==(const Oid& other) const { return dotted == other.dotted; }
    bool operator!=(const Oid& other) const { return dotted != other.dotted; }
    bool operator<(const Oid& other) const { return dotted < other.dotted; }
};

struct Diagnostic {
    std::string phase;
    SpnegoErrorCode code = SpnegoErrorCode::None;
    std::string message;
    std::size_t offset = 0;
};

struct NegotiationDiagnostics {
    std::vector<std::string> events;
    Diagnostic error;
    std::vector<Oid> offered_mechs;
    std::optional<Oid> selected_mech;
    unsigned int response_rounds = 0;
    bool optimistic_token_present = false;
    bool optimistic_token_ignored = false;
    bool mic_required = false;
    bool mic_generated = false;
    bool mic_verified = false;
    bool inbound_mic_verified = false;
    bool completed = false;

    void recordEvent(std::string event) { events.push_back(std::move(event)); }
    bool hasError() const { return error.code != SpnegoErrorCode::None; }
};

class SpnegoParseError : public std::runtime_error {
public:
    SpnegoParseError(SpnegoErrorCode code, std::string message, std::size_t offset = 0)
        : std::runtime_error(std::move(message)), code(code), offset(offset) {}

    SpnegoErrorCode code;
    std::size_t offset;
};

struct NegTokenInit {
    Bytes wire;
    Bytes mech_types_tlv;
    std::vector<Oid> mech_types;
    std::optional<Bytes> req_flags_bit_string;
    std::optional<Bytes> mech_token;
    std::optional<Bytes> mech_list_mic;
};

struct NegTokenResp {
    Bytes wire;
    std::optional<NegState> neg_state;
    std::optional<Oid> supported_mech;
    std::optional<Bytes> response_token;
    std::optional<Bytes> mech_list_mic;
};

struct ParsedToken {
    enum class Kind { Init, Response };

    Kind kind = Kind::Init;
    NegTokenInit init;
    NegTokenResp response;
};

struct ParseResult {
    bool ok = false;
    ParsedToken token;
    Diagnostic diagnostic;
};

struct MechanismTokenResult {
    MechanismStep step = MechanismStep::Failed;
    Bytes output;
    std::string error;
};

struct MechanismMicResult {
    bool ok = false;
    Bytes mic;
    std::string error;
};

struct MechanismVerifyResult {
    bool ok = false;
    std::string error;
};

using ProcessTokenCallback = std::function<MechanismTokenResult(const Bytes& token)>;
using GetMicCallback = std::function<MechanismMicResult(const Bytes& message)>;
using VerifyMicCallback =
    std::function<MechanismVerifyResult(const Bytes& message, const Bytes& mic)>;

struct MechanismHandlers {
    bool supports_mic = false;
    ProcessTokenCallback process_token;
    GetMicCallback get_mic;
    VerifyMicCallback verify_mic;
};

struct MechanismBinding {
    Oid oid;
    std::string display_name;
    MechanismHandlers handlers;
};

class MechanismRegistry {
public:
    void registerMechanism(MechanismBinding binding);
    const MechanismBinding* find(const Oid& oid) const;
    bool contains(const Oid& oid) const;
    std::vector<Oid> oids() const;

private:
    std::map<std::string, MechanismBinding> mechanisms_;
};

struct NegotiationPolicy {
    std::vector<Oid> acceptor_preferences;
    bool strict_mech_list_mic = true;
    bool allow_single_mechanism_without_mic = true;
    bool allow_optimistic_mech_token = true;
    std::size_t max_message_bytes = 16U * 1024U * 1024U;
};

struct InitiatorConfig {
    std::vector<Oid> offered_mechanisms;
    bool include_optimistic_token = true;
    bool strict_mech_list_mic = true;
    bool allow_single_mechanism_without_mic = true;
    std::size_t max_message_bytes = 16U * 1024U * 1024U;
};

struct SpnegoResult {
    SpnegoStatus status = SpnegoStatus::Failed;
    Bytes token;
    NegotiationDiagnostics diagnostics;
};

Oid makeOid(const std::string& dotted);
std::string oidToDotted(const Bytes& content);
Bytes encodeDerLength(std::size_t length);
Bytes encodeDerTlv(std::uint8_t tag, const Bytes& content);
Bytes encodeOidTlv(const Oid& oid);
Bytes encodeMechTypeListTlv(const std::vector<Oid>& mechanisms);
Bytes encodeNegTokenInitWire(const std::vector<Oid>& mechanisms,
                             const std::optional<Bytes>& mech_token = std::nullopt,
                             const std::optional<Bytes>& mech_list_mic = std::nullopt,
                             const std::optional<Bytes>& req_flags_bit_string = std::nullopt,
                             bool wrap_gss_api = true);
Bytes encodeNegTokenRespWire(const std::optional<NegState>& neg_state,
                             const std::optional<Oid>& supported_mech,
                             const std::optional<Bytes>& response_token,
                             const std::optional<Bytes>& mech_list_mic);

ParsedToken parseSpnegoToken(const Bytes& wire);
ParseResult tryParseSpnegoToken(const Bytes& wire);

bool oidListContains(const std::vector<Oid>& mechanisms, const Oid& oid);
bool oidListHasDuplicates(const std::vector<Oid>& mechanisms);

class SpnegoAcceptor {
public:
    SpnegoAcceptor(NegotiationPolicy policy, MechanismRegistry registry);

    SpnegoResult process(const Bytes& token);
    bool completed() const noexcept;
    bool failed() const noexcept;
    const NegotiationDiagnostics& diagnostics() const noexcept;
    const std::optional<Oid>& selectedMechanism() const noexcept;

private:
    enum class Phase { AwaitInit, AwaitClientToken, AwaitClientMic, Completed, Failed };

    SpnegoResult fail(SpnegoStatus status, SpnegoErrorCode code, std::string message,
                      std::size_t offset = 0, Bytes reply = {});
    SpnegoResult handleInit(const ParsedToken& parsed);
    SpnegoResult handleClientResponse(const NegTokenResp& response);
    Bytes buildResponse(NegState state, const Oid* supported_mech, const Bytes* response_token,
                        const Bytes* mech_list_mic) const;
    bool micRequiredAtGate() const;
    const MechanismBinding* selectedBinding() const;

    NegotiationPolicy policy_;
    MechanismRegistry registry_;
    NegotiationDiagnostics diagnostics_;
    Phase phase_ = Phase::AwaitInit;
    Bytes original_mech_types_der_;
    std::vector<Oid> offered_mechanisms_;
    std::optional<Oid> selected_mechanism_;
    bool selected_is_client_first_ = false;
    bool mic_required_ = false;
    bool mechanism_complete_ = false;
    bool initial_continuation_seen_ = false;
    unsigned int client_token_rounds_ = 0;
};

class SpnegoInitiator {
public:
    SpnegoInitiator(InitiatorConfig config, MechanismRegistry registry);

    SpnegoResult start();
    SpnegoResult process(const Bytes& server_token);
    bool completed() const noexcept;
    bool failed() const noexcept;
    const NegotiationDiagnostics& diagnostics() const noexcept;
    const std::optional<Oid>& selectedMechanism() const noexcept;
    const Bytes& originalMechTypesDer() const noexcept;

private:
    enum class Phase { Created, AwaitFirstResponse, AwaitServerResponse, Completed, Failed };

    SpnegoResult fail(SpnegoStatus status, SpnegoErrorCode code, std::string message,
                      std::size_t offset = 0);
    SpnegoResult handleResponse(const NegTokenResp& response);
    SpnegoResult emitClientResponse(const Bytes& mechanism_token, const Bytes* mic);
    bool micRequiredForOutgoing() const;
    const MechanismBinding* selectedBinding() const;

    InitiatorConfig config_;
    MechanismRegistry registry_;
    NegotiationDiagnostics diagnostics_;
    Phase phase_ = Phase::Created;
    Bytes original_mech_types_der_;
    std::optional<Oid> selected_mechanism_;
    bool optimistic_sent_ = false;
    bool mechanism_complete_ = false;
    bool additional_mechanism_round_seen_ = false;
    bool renegotiated_ = false;
    unsigned int server_response_rounds_ = 0;
};

} // namespace spnego
