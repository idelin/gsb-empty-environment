#ifndef MSCHAPV2_MSCHAPV2_H
#define MSCHAPV2_MSCHAPV2_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mschapv2 {

inline constexpr std::size_t kChallengeLength = 16;
inline constexpr std::size_t kChallengeHashLength = 8;
inline constexpr std::size_t kNtPasswordHashLength = 16;
inline constexpr std::size_t kNtResponseLength = 24;
inline constexpr std::size_t kAuthenticatorResponseLength = 20;
inline constexpr std::size_t kMasterKeyLength = 16;
inline constexpr std::size_t kSessionKeyLength = 16;

using ByteArray8 = std::array<std::uint8_t, kChallengeHashLength>;
using ByteArray16 = std::array<std::uint8_t, kChallengeLength>;
using ByteArray20 = std::array<std::uint8_t, kAuthenticatorResponseLength>;
using ByteArray24 = std::array<std::uint8_t, kNtResponseLength>;
using Bytes = std::vector<std::uint8_t>;

struct ByteView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    constexpr ByteView() = default;
    constexpr ByteView(const std::uint8_t* bytes, std::size_t count)
        : data(bytes), size(count) {}

    static ByteView from(const Bytes& bytes) noexcept {
        return ByteView(bytes.data(), bytes.size());
    }

    static ByteView from(const std::string& text) noexcept {
        return ByteView(reinterpret_cast<const std::uint8_t*>(text.data()),
                        text.size());
    }

    static ByteView from(std::string_view text) noexcept {
        return ByteView(reinterpret_cast<const std::uint8_t*>(text.data()),
                        text.size());
    }

    constexpr bool empty() const noexcept { return size == 0; }
};

enum class MessageCode : std::uint8_t {
    Challenge = 1,
    Response = 2,
    Success = 3,
    Failure = 4,
};

enum class ErrorCode {
    None = 0,
    CryptoBackendMissing,
    CryptoFailure,
    TruncatedPacket,
    LengthMismatch,
    UnexpectedCode,
    InvalidValueSize,
    LegacyFallback,
    EmptyName,
    InvalidName,
    ReservedBitsNonZero,
    InvalidFlags,
    MalformedFields,
    DuplicateField,
    UnknownField,
    MissingRequiredField,
    UnsupportedVersion,
    InvalidAuthenticatorResponse,
    InvalidPassword,
    PasswordTooLong,
    AuthenticationFailed,
    AuthenticatorResponseMismatch,
    IdentifierMismatch,
    InvalidState,
    ReplayDetected,
    ReflectionDetected,
    ReplayCapacityExceeded,
};

std::string_view error_name(ErrorCode code) noexcept;
std::string_view error_message(ErrorCode code) noexcept;

template <typename T>
class Result {
public:
    Result(T value) : value_(std::move(value)), error_(ErrorCode::None) {}

    Result(ErrorCode error, std::string message)
        : error_(error), message_(std::move(message)) {}

    bool ok() const noexcept {
        return error_ == ErrorCode::None && value_.has_value();
    }

    explicit operator bool() const noexcept { return ok(); }

    ErrorCode error() const noexcept { return error_; }

    const std::string& message() const noexcept { return message_; }

    const T& value() const& { return *value_; }
    T& value() & { return *value_; }
    T&& value() && { return std::move(*value_); }

    const T* get() const noexcept { return value_ ? &*value_ : nullptr; }
    T* get() noexcept { return value_ ? &*value_ : nullptr; }

    const T& operator*() const& { return *value_; }
    T& operator*() & { return *value_; }

    const T* operator->() const { return value_ ? &*value_ : nullptr; }
    T* operator->() { return value_ ? &*value_ : nullptr; }

private:
    std::optional<T> value_;
    ErrorCode error_ = ErrorCode::None;
    std::string message_;
};

using DigestFunction =
    bool (*)(void* context, const std::uint8_t* input, std::size_t input_size,
             std::uint8_t* output);
using DesEncryptFunction =
    bool (*)(void* context, const std::uint8_t* key,
             const std::uint8_t* plaintext, std::uint8_t* ciphertext);

struct DigestCallback {
    void* context = nullptr;
    DigestFunction function = nullptr;

    bool ready() const noexcept { return function != nullptr; }

    bool operator()(const std::uint8_t* input, std::size_t input_size,
                    std::uint8_t* output) const {
        return function != nullptr &&
               function(context, input, input_size, output);
    }
};

struct DesEncryptCallback {
    void* context = nullptr;
    DesEncryptFunction function = nullptr;

    bool ready() const noexcept { return function != nullptr; }

    bool operator()(const std::uint8_t* key, const std::uint8_t* plaintext,
                    std::uint8_t* ciphertext) const {
        return function != nullptr &&
               function(context, key, plaintext, ciphertext);
    }
};

struct CryptoBackend {
    DigestCallback md4;
    DigestCallback sha1;
    DesEncryptCallback des_encrypt;

    bool ready() const noexcept {
        return md4.ready() && sha1.ready() && des_encrypt.ready();
    }
};

struct ChallengePacket {
    MessageCode code = MessageCode::Challenge;
    std::uint8_t identifier = 0;
    std::uint16_t length = 0;
    std::uint16_t value_size = 0;
    ByteArray16 authenticator_challenge{};
    std::string name;
};

struct ResponsePacket {
    MessageCode code = MessageCode::Response;
    std::uint8_t identifier = 0;
    std::uint16_t length = 0;
    std::uint16_t value_size = 0;
    ByteArray16 peer_challenge{};
    std::array<std::uint8_t, 8> reserved{};
    ByteArray24 nt_response{};
    std::uint8_t flags = 0;
    std::string name;
};

struct MessageFields {
    std::optional<std::string> s;
    std::optional<std::string> m;
    std::optional<std::string> e;
    std::optional<std::string> r;
    std::optional<std::string> c;
    std::optional<std::string> v;
};

struct SuccessPacket {
    MessageCode code = MessageCode::Success;
    std::uint8_t identifier = 0;
    std::uint16_t length = 0;
    MessageFields fields;
    ByteArray20 authenticator_response{};
    std::string authenticator_response_text;
};

struct FailurePacket {
    MessageCode code = MessageCode::Failure;
    std::uint8_t identifier = 0;
    std::uint16_t length = 0;
    MessageFields fields;
};

Result<ChallengePacket> parse_challenge(ByteView packet);
Result<ResponsePacket> parse_response(ByteView packet);
Result<SuccessPacket> parse_success(ByteView packet);
Result<FailurePacket> parse_failure(ByteView packet);

inline Result<ChallengePacket> parse_challenge(const Bytes& packet) {
    return parse_challenge(ByteView::from(packet));
}

inline Result<ResponsePacket> parse_response(const Bytes& packet) {
    return parse_response(ByteView::from(packet));
}

inline Result<SuccessPacket> parse_success(const Bytes& packet) {
    return parse_success(ByteView::from(packet));
}

inline Result<SuccessPacket> parse_success(std::string_view packet) {
    return parse_success(ByteView::from(packet));
}

inline Result<FailurePacket> parse_failure(const Bytes& packet) {
    return parse_failure(ByteView::from(packet));
}

inline Result<FailurePacket> parse_failure(std::string_view packet) {
    return parse_failure(ByteView::from(packet));
}

Result<Bytes> utf8_to_utf16le(std::string_view utf8);

Result<ByteArray16> nt_password_hash_utf16le(ByteView password_utf16le,
                                              const CryptoBackend& crypto);
Result<ByteArray16> nt_password_hash(std::string_view password_utf8,
                                     const CryptoBackend& crypto);

Result<ByteArray8> challenge_hash(const ByteArray16& peer_challenge,
                                  const ByteArray16& authenticator_challenge,
                                  ByteView user_name,
                                  const CryptoBackend& crypto);

Result<ByteArray24> challenge_response(const ByteArray8& challenge,
                                       const ByteArray16& password_hash,
                                       const CryptoBackend& crypto);

struct NtResponse {
    ByteArray8 challenge{};
    ByteArray24 nt_response{};
};

Result<NtResponse> generate_nt_response(
    const ByteArray16& authenticator_challenge,
    const ByteArray16& peer_challenge, ByteView user_name,
    std::string_view password_utf8, const CryptoBackend& crypto);

Result<NtResponse> generate_nt_response_from_hash(
    const ByteArray16& authenticator_challenge,
    const ByteArray16& peer_challenge, ByteView user_name,
    const ByteArray16& password_hash, const CryptoBackend& crypto);

struct AuthenticatorResponse {
    ByteArray20 digest{};
    std::string text;
};

Result<AuthenticatorResponse> generate_authenticator_response(
    const ByteArray16& password_hash_hash,
    const ByteArray24& nt_response, const ByteArray8& challenge,
    const CryptoBackend& crypto);

Result<AuthenticatorResponse> generate_authenticator_response(
    const ByteArray24& nt_response, const ByteArray16& peer_challenge,
    const ByteArray16& authenticator_challenge, ByteView user_name,
    std::string_view password_utf8, const CryptoBackend& crypto);

Result<ByteArray16> get_master_key(const ByteArray16& password_hash_hash,
                                   const ByteArray24& nt_response,
                                   const CryptoBackend& crypto);

struct SessionKeys {
    std::array<std::uint8_t, kSessionKeyLength> client_to_server{};
    std::array<std::uint8_t, kSessionKeyLength> server_to_client{};
};

Result<SessionKeys> derive_session_keys(const ByteArray16& master_key,
                                        const CryptoBackend& crypto);

bool constant_time_equal(const std::uint8_t* left, const std::uint8_t* right,
                         std::size_t size) noexcept;

class ReplayGuard {
public:
    explicit ReplayGuard(std::size_t max_entries = 65536);

    ReplayGuard(const ReplayGuard&) = delete;
    ReplayGuard& operator=(const ReplayGuard&) = delete;
    ~ReplayGuard();

    ErrorCode check_and_record(const ByteArray16& authenticator_challenge,
                               const ByteArray16& peer_challenge);

    void reset();
    std::size_t size() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct VerifiedResponse {
    std::string user_name;
    ByteArray8 challenge{};
    ByteArray16 password_hash{};
    ByteArray16 password_hash_hash{};
    ByteArray20 expected_authenticator_response{};
    std::string expected_authenticator_response_text;
    ByteArray16 master_key{};
    SessionKeys session_keys{};
};

struct AuthenticatedSession {
    std::uint8_t identifier = 0;
    std::string user_name;
    ByteArray24 nt_response{};
    ByteArray16 master_key{};
    SessionKeys session_keys{};
    ByteArray20 authenticator_response{};
};

enum class HandshakeState {
    Idle,
    ChallengeReceived,
    ResponseVerified,
    Succeeded,
    Failed,
};

class HandshakeVerifier {
public:
    explicit HandshakeVerifier(
        CryptoBackend crypto,
        std::shared_ptr<ReplayGuard> replay_guard = nullptr);
    HandshakeVerifier(CryptoBackend crypto, ReplayGuard& replay_guard);

    HandshakeVerifier(const HandshakeVerifier&) = delete;
    HandshakeVerifier& operator=(const HandshakeVerifier&) = delete;
    HandshakeVerifier(HandshakeVerifier&&) noexcept;
    HandshakeVerifier& operator=(HandshakeVerifier&&) noexcept;
    ~HandshakeVerifier();

    Result<ChallengePacket> accept_challenge(ByteView packet);
    Result<VerifiedResponse> accept_response(ByteView packet,
                                             std::string_view password_utf8);
    Result<VerifiedResponse> accept_response_hash(
        ByteView packet, const ByteArray16& password_hash);
    Result<AuthenticatedSession> accept_success(ByteView packet);
    Result<FailurePacket> accept_failure(ByteView packet);

    HandshakeState state() const noexcept;
    const CryptoBackend& crypto() const noexcept;
    ReplayGuard& replay_guard();
    const ReplayGuard& replay_guard() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

Result<AuthenticatedSession> verify_handshake(
    ByteView challenge_packet, ByteView response_packet,
    ByteView success_packet, std::string_view password_utf8,
    const CryptoBackend& crypto, ReplayGuard& replay_guard);

}  // namespace mschapv2

#endif  // MSCHAPV2_MSCHAPV2_H
