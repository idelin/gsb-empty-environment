#ifndef GPSK_GPSK_H
#define GPSK_GPSK_H

#include "gpsk/crypto.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace gpsk {

constexpr std::uint8_t kEapTypeGpsk = 51;
constexpr std::size_t kRandLen = 32;
constexpr std::size_t kMacLen = 16;
constexpr std::size_t kKeyLen = 16;
constexpr std::size_t kMskLen = 64;
constexpr std::size_t kEmskLen = 64;

enum class Opcode : std::uint8_t {
    Gpsk1 = 0x01,
    Gpsk2 = 0x02,
    Gpsk3 = 0x03,
    Gpsk4 = 0x04,
    Fail = 0x05,
    ProtectedFail = 0x06,
};

struct CipherSuite {
    std::uint32_t vendor = 0;
    std::uint16_t specifier = 0;

    friend bool operator==(const CipherSuite& a, const CipherSuite& b) {
        return a.vendor == b.vendor && a.specifier == b.specifier;
    }
    friend bool operator!=(const CipherSuite& a, const CipherSuite& b) {
        return !(a == b);
    }
};

inline constexpr std::uint32_t kIetfVendor = 0x00000000;
inline constexpr std::uint16_t kAesCmac128Specifier = 0x0001;
inline constexpr std::uint16_t kHmacSha256Specifier = 0x0002;
inline constexpr CipherSuite kAesCmac128{kIetfVendor, kAesCmac128Specifier};
inline constexpr CipherSuite kHmacSha256{kIetfVendor, kHmacSha256Specifier};

bool ciphersuite_supported(const CipherSuite& suite) noexcept;
std::size_t ciphersuite_mac_length(const CipherSuite& suite) noexcept;

enum class Error {
    None = 0,
    InvalidConfiguration,
    InvalidOpcode,
    Truncated,
    LengthOverflow,
    TrailingBytes,
    EmptyIdentity,
    InvalidCiphersuiteList,
    InvalidCiphersuite,
    CiphersuiteListMismatch,
    CiphersuiteNotOffered,
    CiphersuiteNotAllowed,
    UnsupportedCiphersuite,
    RandomReflection,
    NonceMismatch,
    IdentityMismatch,
    MacVerificationFailed,
    PayloadTooLarge,
    InvalidMacLength,
    UnexpectedMessage,
    ReplayDetected,
    CryptoFailure,
};

std::string_view error_name(Error error) noexcept;

struct Status {
    Error error = Error::None;
    bool ok = false;

    explicit operator bool() const noexcept { return ok; }
    static Status success() { return Status{Error::None, true}; }
    static Status failure(Error e) { return Status{e, false}; }
};

template <typename T>
struct Result {
    T value{};
    Error error = Error::None;
    bool ok = false;

    explicit operator bool() const noexcept { return ok; }

    static Result success(T v) {
        Result r;
        r.value = std::move(v);
        r.ok = true;
        return r;
    }
    static Result failure(Error e) {
        Result r;
        r.error = e;
        return r;
    }
};

struct Gpsk1 {
    Bytes id_server;
    std::array<std::uint8_t, kRandLen> rand_server{};
    std::vector<CipherSuite> csuite_list;
};

struct Gpsk2 {
    Bytes id_client;
    Bytes id_server;
    std::array<std::uint8_t, kRandLen> rand_client{};
    std::array<std::uint8_t, kRandLen> rand_server{};
    std::vector<CipherSuite> csuite_list;
    CipherSuite csuite_sel{};
    Bytes pd_payload_1;
    Bytes mac_server;

    // Exact bytes covered by MAC_Server as received on the wire. Decoding
    // fills this; encoding ignores it and regenerates the covered bytes.
    Bytes mac_input;
};

struct Gpsk3 {
    std::array<std::uint8_t, kRandLen> rand_client{};
    std::array<std::uint8_t, kRandLen> rand_server{};
    Bytes id_server;
    CipherSuite csuite_sel{};
    Bytes pd_payload_2;
    Bytes mac_client;

    // Exact bytes covered by MAC_Client as received on the wire.
    Bytes mac_input;
};

struct Gpsk4 {
    Bytes pd_payload_3;
    Bytes mac_client;

    // Exact bytes covered by MAC_Client as received on the wire.
    Bytes mac_input;
};

Bytes encode_ciphersuite(const CipherSuite& suite);
Result<CipherSuite> decode_ciphersuite(const std::uint8_t* data, std::size_t len);

Bytes gpsk2_mac_input(const Gpsk2& message);
Bytes gpsk3_mac_input(const Gpsk3& message);
Bytes gpsk4_mac_input(const Gpsk4& message);

Result<Bytes> encode_gpsk1(const Gpsk1& message);
Result<Gpsk1> decode_gpsk1(const Bytes& packet);

Result<Bytes> encode_gpsk2(const Gpsk2& message);
Result<Gpsk2> decode_gpsk2(const Bytes& packet);

Result<Bytes> encode_gpsk3(const Gpsk3& message);
Result<Gpsk3> decode_gpsk3(const Bytes& packet);

Result<Bytes> encode_gpsk4(const Gpsk4& message);
Result<Gpsk4> decode_gpsk4(const Bytes& packet, std::size_t mac_len = kMacLen);

struct SessionKeys {
    std::array<std::uint8_t, kKeyLen> mk{};
    std::array<std::uint8_t, kKeyLen> sk{};
    std::array<std::uint8_t, kKeyLen> pk{};
    std::array<std::uint8_t, kMskLen> msk{};
    std::array<std::uint8_t, kEmskLen> emsk{};

    SessionKeys() = default;
    SessionKeys(const SessionKeys&) = default;
    SessionKeys& operator=(const SessionKeys&) = default;
    SessionKeys(SessionKeys&&) noexcept = default;
    SessionKeys& operator=(SessionKeys&&) noexcept = default;
    ~SessionKeys() { clear(); }

    void clear() noexcept;
};

Result<SessionKeys> derive_keys(
    const Bytes& psk,
    const CipherSuite& csuite_sel,
    const std::array<std::uint8_t, kRandLen>& rand_client,
    const Bytes& id_client,
    const std::array<std::uint8_t, kRandLen>& rand_server,
    const Bytes& id_server);

using RandomFn = std::function<bool(std::uint8_t* out, std::size_t len)>;

struct SessionConfig {
    Bytes psk;
    Bytes identity;
    std::vector<CipherSuite> allowed_suites{kAesCmac128};
    std::vector<CipherSuite> offered_suites;
    std::optional<Bytes> expected_peer_identity;
    std::size_t max_payload_len = 65535;
    RandomFn random;
};

enum class SessionState {
    Idle,
    WaitGpsk2,
    WaitGpsk3,
    WaitGpsk4,
    Completed,
    Failed,
};

class ServerSession {
public:
    explicit ServerSession(SessionConfig config);

    Result<Bytes> start();
    Result<Bytes> handle_gpsk2(const Bytes& packet,
                               const Bytes& pd_payload_2 = {});
    Status handle_gpsk4(const Bytes& packet);

    SessionState state() const noexcept { return state_; }
    bool completed() const noexcept { return state_ == SessionState::Completed; }
    Error last_error() const noexcept { return last_error_; }
    const SessionKeys& keys() const noexcept {
        return completed() ? keys_ : empty_keys_;
    }

    const Gpsk1& challenge() const noexcept { return challenge_; }
    const Bytes& client_identity() const noexcept { return id_client_; }
    const Bytes& received_payload_1() const noexcept { return received_pd_payload_1_; }
    const Bytes& received_payload_3() const noexcept { return received_pd_payload_3_; }

private:
    void fail(Error error) noexcept;
    bool check_config() noexcept;
    bool generate_rand(std::array<std::uint8_t, kRandLen>& out) noexcept;

    SessionConfig config_;
    SessionState state_ = SessionState::Idle;
    Error last_error_ = Error::None;
    SessionKeys keys_;
    SessionKeys empty_keys_{};
    bool keys_derived_ = false;

    Gpsk1 challenge_{};
    Bytes id_client_;
    Bytes received_pd_payload_1_;
    Bytes received_pd_payload_3_;
    CipherSuite selected_{};
};

class ClientSession {
public:
    explicit ClientSession(SessionConfig config);

    Result<Bytes> handle_gpsk1(const Bytes& packet,
                               const Bytes& pd_payload_1 = {});
    Result<Bytes> handle_gpsk3(const Bytes& packet,
                               const Bytes& pd_payload_3 = {});

    SessionState state() const noexcept { return state_; }
    bool completed() const noexcept { return state_ == SessionState::Completed; }
    Error last_error() const noexcept { return last_error_; }
    const SessionKeys& keys() const noexcept {
        return completed() ? keys_ : empty_keys_;
    }

    const Bytes& server_identity() const noexcept { return id_server_; }
    const Bytes& received_payload_2() const noexcept { return received_pd_payload_2_; }
    CipherSuite selected_suite() const noexcept { return selected_; }

private:
    void fail(Error error) noexcept;
    bool check_config() noexcept;
    bool generate_rand(std::array<std::uint8_t, kRandLen>& out) noexcept;
    bool is_allowed(const CipherSuite& suite) const noexcept;

    SessionConfig config_;
    SessionState state_ = SessionState::Idle;
    Error last_error_ = Error::None;
    SessionKeys keys_;
    SessionKeys empty_keys_{};
    bool keys_derived_ = false;

    Bytes id_server_;
    std::array<std::uint8_t, kRandLen> rand_server_{};
    std::array<std::uint8_t, kRandLen> rand_client_{};
    std::vector<CipherSuite> csuite_list_;
    CipherSuite selected_{};
    Bytes received_pd_payload_2_;
};

} // namespace gpsk

#endif
