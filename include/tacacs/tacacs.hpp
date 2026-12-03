#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace tacacs {

using Bytes = std::vector<std::uint8_t>;
using HashFunction = std::function<Bytes(const Bytes&)>;

inline constexpr std::uint8_t kHeaderSize = 12;
inline constexpr std::uint8_t kMajorVersion = 0x0C;
inline constexpr std::uint8_t kMinorVersionZero = 0x00;
inline constexpr std::uint8_t kMinorVersionOne = 0x01;
inline constexpr std::uint8_t kUnencryptedFlag = 0x01;
inline constexpr std::uint8_t kSingleConnectFlag = 0x04;
inline constexpr std::uint8_t kKnownHeaderFlags =
    kUnencryptedFlag | kSingleConnectFlag;

enum class ErrorCode {
    None = 0,
    TruncatedHeader,
    InvalidMajorVersion,
    InvalidMinorVersion,
    InvalidMessageType,
    InvalidSequence,
    ReservedHeaderFlag,
    PlaintextForbidden,
    ZeroSessionId,
    LengthMismatch,
    PayloadTooLarge,
    EmptySecret,
    HashUnavailable,
    InvalidHashOutput,
    MalformedBody,
    LengthFieldsMismatch,
    FieldTooLong,
    ArgCountTooLarge,
    InvalidPrivilege,
    PrivilegeExceeded,
    PrivilegeMismatch,
    ControlCharacter,
    InvalidArgument,
    DuplicateCommandKey,
    DuplicatePrivilegeKey,
    UnknownUser,
    MissingCommand,
    UnauthorizedCommand,
    BlockedCommandArgument,
    SessionNotFound,
    DuplicateSession,
    SequenceOutOfOrder,
    SequenceWrap,
    SessionCapacity,
    SecretMismatch,
    NotAuthenticated,
    UnsupportedAuthentication,
    AuthenticationFlowViolation,
    InvalidReplyStatus,
    UnsupportedMessage
};

struct Status {
    ErrorCode code = ErrorCode::None;
    std::string detail;

    static Status ok() noexcept;
    static Status fail(ErrorCode code, std::string detail);

    bool is_ok() const noexcept { return code == ErrorCode::None; }
    explicit operator bool() const noexcept { return is_ok(); }
};

template <typename T>
struct ParseResult {
    T value{};
    Status status = Status::ok();

    bool is_ok() const noexcept { return status.is_ok(); }
    explicit operator bool() const noexcept { return is_ok(); }
};

using BytesResult = ParseResult<Bytes>;

enum class MessageType : std::uint8_t {
    Authen = 0x01,
    Author = 0x02,
    Acct = 0x03
};

enum class HeaderRole {
    ClientRequest,
    ServerReply
};

struct Header {
    std::uint8_t major_version = kMajorVersion;
    std::uint8_t minor_version = kMinorVersionZero;
    MessageType type = MessageType::Authen;
    std::uint8_t seq_no = 0;
    std::uint8_t flags = 0;
    std::uint32_t session_id = 0;
    std::uint32_t length = 0;

    std::uint8_t version_byte() const noexcept {
        return static_cast<std::uint8_t>((major_version << 4U) | minor_version);
    }
};

struct HeaderLimits {
    std::size_t max_body_length = 65535;
    bool allow_unencrypted = false;
};

ParseResult<Header> parse_header(
    const Bytes& packet,
    const HeaderLimits& limits = HeaderLimits{},
    HeaderRole role = HeaderRole::ClientRequest);

BytesResult encode_header(const Header& header);

Bytes md5_hash(const Bytes& input);

BytesResult tacacs_crypt(
    const Header& header,
    const Bytes& shared_secret,
    const HashFunction& hash,
    const Bytes& input);

inline BytesResult encrypt_payload(
    const Header& header,
    const Bytes& shared_secret,
    const HashFunction& hash,
    const Bytes& plaintext) {
    return tacacs_crypt(header, shared_secret, hash, plaintext);
}

inline BytesResult decrypt_payload(
    const Header& header,
    const Bytes& shared_secret,
    const HashFunction& hash,
    const Bytes& ciphertext) {
    return tacacs_crypt(header, shared_secret, hash, ciphertext);
}

enum class SessionAdmission {
    NewSession,
    ContinuingSession
};

struct SessionAdmitResult {
    SessionAdmission admission = SessionAdmission::NewSession;
    Status status = Status::ok();

    bool is_ok() const noexcept { return status.is_ok(); }
    explicit operator bool() const noexcept { return is_ok(); }
};

class SessionTracker {
public:
    explicit SessionTracker(std::size_t max_remembered_sessions = 1024);

    SessionAdmitResult admit(std::uint32_t session_id, std::uint8_t client_seq_no);
    Status finish(std::uint32_t session_id);
    bool knows(std::uint32_t session_id) const;
    std::size_t size() const noexcept;
    void clear() noexcept;

private:
    struct Entry {
        std::uint8_t next_seq_no = 1;
        bool active = true;
    };

    std::size_t max_sessions_;
    std::map<std::uint32_t, Entry> sessions_;
    std::vector<std::uint32_t> insertion_order_;
};

struct ParseLimits {
    std::size_t max_field_length = 65535;
    std::size_t max_arg_count = 255;
};

enum class AuthenAction : std::uint8_t {
    Login = 0x01,
    Chpass = 0x02,
    SendAuth = 0x04
};

enum class AuthenType : std::uint8_t {
    Ascii = 0x01,
    Pap = 0x02,
    Chap = 0x03,
    Arap = 0x04,
    MsChap = 0x05,
    MsChapV2 = 0x06
};

enum class AuthenService : std::uint8_t {
    None = 0x00,
    Login = 0x01,
    Enable = 0x02,
    Ppp = 0x03,
    Arap = 0x04,
    Pt = 0x05,
    Rcmd = 0x06,
    X25 = 0x07,
    Nasi = 0x08,
    FwProxy = 0x09
};

enum class AuthenStatus : std::uint8_t {
    Pass = 0x01,
    Fail = 0x02,
    GetData = 0x03,
    GetUser = 0x04,
    GetPass = 0x05,
    Restart = 0x06,
    Error = 0x07,
    Follow = 0x21
};

inline constexpr std::uint8_t kAuthenReplyNoEchoFlag = 0x01;
inline constexpr std::uint8_t kAuthenContinueAbortFlag = 0x01;

struct AuthenStart {
    std::uint8_t action = static_cast<std::uint8_t>(AuthenAction::Login);
    std::uint8_t priv_lvl = 0;
    std::uint8_t authen_type = static_cast<std::uint8_t>(AuthenType::Ascii);
    std::uint8_t authen_service =
        static_cast<std::uint8_t>(AuthenService::Login);
    std::string user;
    std::string port;
    std::string rem_addr;
    std::string data;
};

struct AuthenContinue {
    std::string user_msg;
    std::string data;
    std::uint8_t flags = 0;
};

struct AuthenReply {
    AuthenStatus status = AuthenStatus::Pass;
    std::uint8_t flags = 0;
    std::string server_msg;
    std::string data;
};

ParseResult<AuthenStart> parse_authen_start(
    const Bytes& body,
    const ParseLimits& limits = ParseLimits{});
ParseResult<AuthenContinue> parse_authen_continue(
    const Bytes& body,
    const ParseLimits& limits = ParseLimits{});
ParseResult<AuthenReply> parse_authen_reply(
    const Bytes& body,
    const ParseLimits& limits = ParseLimits{});

BytesResult encode_authen_start(
    const AuthenStart& start,
    const ParseLimits& limits = ParseLimits{});
BytesResult encode_authen_continue(
    const AuthenContinue& cont,
    const ParseLimits& limits = ParseLimits{});
BytesResult encode_authen_reply(
    const AuthenReply& reply,
    const ParseLimits& limits = ParseLimits{});

enum class AuthorStatus : std::uint8_t {
    PassAdd = 0x01,
    PassReplace = 0x02,
    Fail = 0x10,
    Error = 0x11,
    Follow = 0x21
};

struct AuthorArgument {
    std::string key;
    std::string value;
    bool optional = false;
    std::string raw;
};

struct AuthorRequest {
    std::uint8_t username_len = 0;
    std::uint8_t authen_method = 0;
    std::uint8_t priv_lvl = 0;
    std::uint8_t authen_type = 0;
    std::uint8_t service = 0;
    std::string username;
    std::string user;
    std::string port;
    std::string rem_addr;
    std::vector<AuthorArgument> args;
};

struct AuthorReply {
    AuthorStatus status = AuthorStatus::Fail;
    std::string server_msg;
    std::vector<AuthorArgument> args;
};

ParseResult<AuthorRequest> parse_author_request(
    const Bytes& body,
    const ParseLimits& limits = ParseLimits{});
ParseResult<AuthorReply> parse_author_reply(
    const Bytes& body,
    const ParseLimits& limits = ParseLimits{});

BytesResult encode_author_request(
    const AuthorRequest& request,
    const ParseLimits& limits = ParseLimits{});
BytesResult encode_author_reply(
    const AuthorReply& reply,
    const ParseLimits& limits = ParseLimits{});

enum class AcctStatus : std::uint8_t {
    Success = 0x01,
    Error = 0x02,
    Follow = 0x21
};

struct AcctRequest {
    std::uint8_t flags = 0;
    std::uint8_t authen_method = 0;
    std::uint8_t priv_lvl = 0;
    std::uint8_t authen_type = 0;
    std::uint8_t authen_service = 0;
    std::string user;
    std::string port;
    std::string rem_addr;
    std::vector<AuthorArgument> args;
};

struct AcctReply {
    AcctStatus status = AcctStatus::Error;
    std::string server_msg;
    std::string data;
    std::vector<AuthorArgument> args;
};

ParseResult<AcctRequest> parse_acct_request(
    const Bytes& body,
    const ParseLimits& limits = ParseLimits{});
ParseResult<AcctReply> parse_acct_reply(
    const Bytes& body,
    const ParseLimits& limits = ParseLimits{});

BytesResult encode_acct_request(
    const AcctRequest& request,
    const ParseLimits& limits = ParseLimits{});
BytesResult encode_acct_reply(
    const AcctReply& reply,
    const ParseLimits& limits = ParseLimits{});

struct PrincipalPolicy {
    std::string username;
    std::uint8_t max_priv_lvl = 0;
    bool require_command = true;
    std::vector<std::string> allowed_commands;
    std::vector<std::string> blocked_cmd_arg_patterns;
};

class PolicyStore {
public:
    Status add(const PrincipalPolicy& policy);
    const PrincipalPolicy* find(std::string_view username) const;
    std::size_t size() const noexcept;

private:
    std::map<std::string, PrincipalPolicy> policies_;
};

struct AuthorizationResult {
    bool allowed = false;
    Status status = Status::ok();
    std::string reason;
};

class AuthorizationArbiter {
public:
    explicit AuthorizationArbiter(const PolicyStore& policies);

    AuthorizationResult authorize(const AuthorRequest& request) const;

private:
    const PolicyStore& policies_;
};

bool wildcard_match(std::string_view pattern, std::string_view value);

using PasswordVerifier = std::function<bool(
    const std::string& username,
    const std::string& credential,
    const AuthenStart& start)>;

struct ServerOptions {
    HeaderLimits header;
    ParseLimits parse;
    std::size_t max_remembered_sessions = 1024;
    std::size_t max_active_sessions = 256;
    bool require_authenticated_authorization = true;
};

struct ProcessResult {
    Status status = Status::ok();
    bool replied = false;
    Bytes reply_packet;
    bool accepted = false;

    explicit operator bool() const noexcept { return status.is_ok(); }
};

class TacacsServer {
public:
    TacacsServer(
        HashFunction hash,
        PasswordVerifier password_verifier,
        PolicyStore policies,
        ServerOptions options = ServerOptions{});

    ProcessResult process(const Bytes& packet, const Bytes& shared_secret);

    Status end_session(std::uint32_t session_id);
    void reset_sessions() noexcept;

private:
    enum class AuthStage {
        Idle,
        AwaitingUser,
        AwaitingPassword,
        Complete
    };

    struct ServerSession {
        Bytes secret;
        AuthStage auth_stage = AuthStage::Idle;
        bool authenticated = false;
        std::uint8_t granted_priv_lvl = 0;
        AuthenStart start;
    };

    ProcessResult fail(Status status, std::uint32_t session_id, bool close);
    ProcessResult make_reply(
        const Header& request_header,
        MessageType type,
        const Bytes& plaintext_body,
        const Bytes& shared_secret);
    ProcessResult handle_authen(
        const Header& header,
        ServerSession& session,
        const Bytes& plaintext_body,
        const Bytes& shared_secret);
    ProcessResult handle_author(
        const Header& header,
        ServerSession& session,
        const Bytes& plaintext_body,
        const Bytes& shared_secret);
    ProcessResult handle_acct(
        const Header& header,
        const Bytes& plaintext_body,
        const Bytes& shared_secret);

    HashFunction hash_;
    PasswordVerifier password_verifier_;
    PolicyStore policies_;
    AuthorizationArbiter authorizer_;
    ServerOptions options_;
    SessionTracker sessions_tracker_;
    std::map<std::uint32_t, ServerSession> sessions_;
};

}  // namespace tacacs
