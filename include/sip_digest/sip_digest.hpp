#ifndef SIP_DIGEST_SIP_DIGEST_HPP
#define SIP_DIGEST_SIP_DIGEST_HPP

#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace sip_digest {

enum class DigestAlgorithm {
    Sha256,
    Sha256Sess,
};

enum class DigestQop {
    Auth,
    AuthInt,
};

enum class ChallengeHeader {
    WwwAuthenticate,
    ProxyAuthenticate,
};

enum class AuthError {
    None,
    MissingCredentials,
    MalformedCredentials,
    UnsupportedScheme,
    AlgorithmDowngrade,
    UnsupportedAlgorithm,
    QopRequired,
    QopDowngrade,
    UnsupportedQop,
    UserhashNotAllowed,
    MissingDirective,
    InvalidNonceCount,
    InvalidResponseFormat,
    UnknownUser,
    UserhashMismatch,
    UserLocked,
    UriMismatch,
    RealmMismatch,
    NonceUnknown,
    NonceRealmMismatch,
    NonceExpired,
    OpaqueMismatch,
    AuthenticationFailed,
    NonceReplay,
    NonceUseLimit,
};

struct DigestPolicy {
    bool require_qop = true;
    bool require_auth_int = false;
    bool allow_auth_int = true;
    bool allow_sha256_sess = true;
    bool allow_userhash = true;

    std::chrono::seconds nonce_lifetime{300};
    std::chrono::seconds stale_grace{300};

    std::size_t nonce_max_uses = 1024;
    std::size_t max_nonce_records = 65536;

    DigestAlgorithm challenge_algorithm = DigestAlgorithm::Sha256;
};

struct UserRecord {
    std::string username;
    std::string password;
    bool locked = false;
};

class UserStore {
public:
    virtual ~UserStore() = default;

    virtual std::optional<UserRecord> find_exact(
        std::string_view username) const = 0;

    virtual std::optional<UserRecord> find_by_userhash(
        std::string_view userhash, std::string_view realm) const = 0;
};

class InMemoryUserStore final : public UserStore {
public:
    bool add_user(std::string username, std::string password,
                  bool locked = false);

    std::optional<UserRecord> find_exact(
        std::string_view username) const override;

    std::optional<UserRecord> find_by_userhash(
        std::string_view userhash, std::string_view realm) const override;

private:
    std::map<std::string, UserRecord, std::less<>> users_;
};

struct RequestContext {
    std::string method;
    std::string request_uri;
    std::string entity_body;
};

struct AuthResult {
    bool authenticated = false;
    bool stale = false;
    AuthError error = AuthError::None;
    std::string username;

    explicit operator bool() const noexcept { return authenticated; }
};

struct AuthChallenge {
    ChallengeHeader header = ChallengeHeader::WwwAuthenticate;
    std::string header_name;
    std::string header_value;
    std::string realm;
    std::string nonce;
    std::string opaque;
    DigestAlgorithm algorithm = DigestAlgorithm::Sha256;
    std::string qop;
    bool stale = false;
};

using SteadyClock = std::function<std::chrono::steady_clock::time_point()>;
using TokenGenerator = std::function<std::string()>;

class DigestAuthEngine {
public:
    DigestAuthEngine(std::string realm, const UserStore& users,
                     DigestPolicy policy = {},
                     SteadyClock clock = {},
                     TokenGenerator token_generator = {});
    ~DigestAuthEngine();

    DigestAuthEngine(const DigestAuthEngine&) = delete;
    DigestAuthEngine& operator=(const DigestAuthEngine&) = delete;
    DigestAuthEngine(DigestAuthEngine&&) noexcept;
    DigestAuthEngine& operator=(DigestAuthEngine&&) noexcept;

    AuthChallenge create_challenge(
        ChallengeHeader header = ChallengeHeader::WwwAuthenticate,
        bool stale = false) const;

    AuthResult authenticate(const RequestContext& request,
                            std::string_view authorization) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::string sha256_hex(std::string_view input);

std::string digest_response(
    std::string_view username, std::string_view realm,
    std::string_view password, DigestAlgorithm algorithm,
    std::string_view nonce, std::string_view nc, std::string_view cnonce,
    std::optional<DigestQop> qop, std::string_view method,
    std::string_view uri, std::string_view entity_body);

std::string algorithm_name(DigestAlgorithm algorithm);
std::string qop_name(DigestQop qop);

std::string normalize_sip_uri(std::string_view uri);

}  // namespace sip_digest

#endif
