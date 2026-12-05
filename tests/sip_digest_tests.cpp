#include "sip_digest/sip_digest.hpp"

#include <chrono>
#include <exception>
#include <functional>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace {

using sip_digest::AuthChallenge;
using sip_digest::AuthError;
using sip_digest::AuthResult;
using sip_digest::ChallengeHeader;
using sip_digest::DigestAlgorithm;
using sip_digest::DigestAuthEngine;
using sip_digest::DigestPolicy;
using sip_digest::DigestQop;
using sip_digest::InMemoryUserStore;
using sip_digest::RequestContext;

void fail(const char* expression, const char* file, int line) {
    throw std::runtime_error(std::string(file) + ":" +
                             std::to_string(line) +
                             ": check failed: " + expression);
}

void fail_values(const char* left_expression, const char* right_expression,
                 const std::string& left, const std::string& right,
                 const char* file, int line) {
    throw std::runtime_error(
        std::string(file) + ":" + std::to_string(line) +
        ": check failed: " + left_expression + " == " + right_expression +
        " (" + left + " != " + right + ")");
}

template <typename T>
std::string describe_value(const T& value) {
    if constexpr (std::is_enum<T>::value) {
        using Underlying = typename std::underlying_type<T>::type;
        return std::to_string(
            static_cast<long long>(static_cast<Underlying>(value)));
    } else {
        std::ostringstream stream;
        stream << value;
        return stream.str();
    }
}

#define CHECK(expression)                                                     \
    do {                                                                      \
        if (!(expression)) {                                                  \
            fail(#expression, __FILE__, __LINE__);                            \
        }                                                                     \
    } while (false)

#define CHECK_EQ(left, right)                                                 \
    do {                                                                      \
        const auto& check_left = (left);                                      \
        const auto& check_right = (right);                                    \
        if (!(check_left == check_right)) {                                    \
            fail_values(#left, #right, describe_value(check_left),             \
                        describe_value(check_right), __FILE__, __LINE__);      \
        }                                                                     \
    } while (false)

#define CHECK_STR_EQ(left, right)                                             \
    do {                                                                      \
        const std::string check_left = (left);                                \
        const std::string check_right = (right);                              \
        if (check_left != check_right) {                                      \
            fail_values(#left, #right, check_left, check_right, __FILE__,      \
                        __LINE__);                                            \
        }                                                                     \
    } while (false)

struct ManualClock {
    std::chrono::steady_clock::time_point now =
        std::chrono::steady_clock::time_point{};
};

struct TokenSequence {
    std::size_t counter = 0U;

    std::string next() {
        ++counter;
        return "token-" + std::to_string(counter);
    }
};

std::string quote(std::string_view value) {
    std::string output = "\"";
    for (const char character : value) {
        if (character == '"' || character == '\\') {
            output.push_back('\\');
        }
        output.push_back(character);
    }
    output.push_back('"');
    return output;
}

struct AuthHeaderOptions {
    DigestAlgorithm algorithm = DigestAlgorithm::Sha256;
    std::optional<DigestQop> qop = DigestQop::Auth;
    std::string nc = "00000001";
    std::string cnonce = "client-cnonce";
    bool userhash = false;
};

std::string make_authorization(
    const AuthChallenge& challenge, std::string_view username,
    std::string_view password, std::string_view method,
    std::string_view request_uri, std::string_view credential_uri,
    std::string_view entity_body, const AuthHeaderOptions& options) {
    static_cast<void>(request_uri);
    const std::string nc = options.qop.has_value() ? options.nc : "";
    const std::string cnonce =
        options.qop.has_value() ? options.cnonce : "";
    const std::string response = sip_digest::digest_response(
        username, challenge.realm, password, options.algorithm,
        challenge.nonce, nc, cnonce, options.qop, method, credential_uri,
        entity_body);

    std::string header = "Digest username=" + quote(username);
    header.append(", realm=");
    header.append(quote(challenge.realm));
    header.append(", nonce=");
    header.append(quote(challenge.nonce));
    header.append(", uri=");
    header.append(quote(credential_uri));
    header.append(", response=");
    header.append(quote(response));
    header.append(", algorithm=");
    header.append(sip_digest::algorithm_name(options.algorithm));
    header.append(", opaque=");
    header.append(quote(challenge.opaque));
    if (options.qop.has_value()) {
        header.append(", qop=");
        header.append(quote(sip_digest::qop_name(*options.qop)));
        header.append(", nc=");
        header.append(quote(nc));
        header.append(", cnonce=");
        header.append(quote(cnonce));
    }
    if (options.userhash) {
        header.append(", userhash=true");
    }
    return header;
}

struct Harness {
    ManualClock clock;
    TokenSequence tokens;
    InMemoryUserStore users;

    DigestAuthEngine make_engine(std::string realm,
                                 DigestPolicy policy = {}) {
        return DigestAuthEngine(
            std::move(realm), users, std::move(policy),
            [this]() { return clock.now; },
            [this]() { return tokens.next(); });
    }
};

void test_sha256_vectors() {
    CHECK_STR_EQ(
        sip_digest::sha256_hex(""),
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK_STR_EQ(
        sip_digest::sha256_hex("abc"),
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK_STR_EQ(
        sip_digest::sha256_hex(
            "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    const std::string million_a(1000000U, 'a');
    CHECK_STR_EQ(
        sip_digest::sha256_hex(million_a),
        "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

void test_digest_response_vectors() {
    CHECK_STR_EQ(
        sip_digest::digest_response(
            "Mufasa", "http-auth@example.org", "Circle of Life",
            DigestAlgorithm::Sha256,
            "7ypf/xlj9XXwfDPEoM4URrv/xwf94BcCAzFZH4GiTo0v",
            "00000001",
            "f2/wE4q74E6zIJEtWaHKaf5wv/H5QzzpXusqGemxURZJ",
            DigestQop::Auth, "GET", "/dir/index.html", ""),
        "753927fa0e85d155564e2e272a28d1802ca10daf4496794697cf8db5856cb6c1");

    CHECK_STR_EQ(
        sip_digest::digest_response(
            "alice", "voip.example", "secret",
            DigestAlgorithm::Sha256Sess, "n123", "00000001", "c456",
            DigestQop::Auth, "REGISTER", "sip:alice@example.com", ""),
        "bb78b3632c4613c76b08ca555c768b168c30806bcb2db9a7aff4571708aa4501");

    const std::string body =
        "v=0\r\no=alice 1 1 IN IP4 192.0.2.1\r\n";
    CHECK_STR_EQ(
        sip_digest::digest_response(
            "alice", "voip.example", "secret", DigestAlgorithm::Sha256,
            "n123", "00000001", "c456", DigestQop::AuthInt, "INVITE",
            "sip:alice@example.com", body),
        "927e38a15f8c8e3be12faaa2b19939e3e66dc8544576ffa218d92fb88535eba2");
}

void test_sha256_auth_and_uri_normalization() {
    Harness harness;
    harness.users.add_user("alice", "correct-password");
    auto engine = harness.make_engine("voip.example");

    const AuthChallenge challenge = engine.create_challenge();
    CHECK_STR_EQ(challenge.header_name, "WWW-Authenticate");
    CHECK_EQ(challenge.algorithm, DigestAlgorithm::Sha256);
    CHECK(challenge.header_value.find("algorithm=SHA-256") !=
          std::string::npos);
    CHECK(challenge.header_value.find("qop=\"auth,auth-int\"") !=
          std::string::npos);
    CHECK(challenge.header_value.find("userhash=true") != std::string::npos);

    const std::string credential_uri = "SIP:alice@EXAMPLE.com:5060";
    const std::string request_uri = "sip:alice@example.com";
    AuthHeaderOptions options;
    const std::string authorization = make_authorization(
        challenge, "alice", "correct-password", "REGISTER", request_uri,
        credential_uri, "", options);

    RequestContext request;
    request.method = "REGISTER";
    request.request_uri = request_uri;
    const AuthResult result = engine.authenticate(request, authorization);
    CHECK(result.authenticated);
    CHECK(!result.stale);
    CHECK_EQ(result.error, AuthError::None);
    CHECK_STR_EQ(result.username, "alice");

    const AuthChallenge proxy_challenge =
        engine.create_challenge(ChallengeHeader::ProxyAuthenticate);
    CHECK_STR_EQ(proxy_challenge.header_name, "Proxy-Authenticate");
}

void test_sha256_sess() {
    Harness harness;
    harness.users.add_user("alice", "correct-password");
    DigestPolicy policy;
    policy.challenge_algorithm = DigestAlgorithm::Sha256Sess;
    auto engine = harness.make_engine("voip.example", policy);

    const AuthChallenge challenge = engine.create_challenge();
    CHECK_EQ(challenge.algorithm, DigestAlgorithm::Sha256Sess);
    CHECK(challenge.header_value.find("algorithm=SHA-256-sess") !=
          std::string::npos);

    AuthHeaderOptions options;
    options.algorithm = DigestAlgorithm::Sha256Sess;
    options.cnonce = "sess-cnonce";
    const std::string authorization = make_authorization(
        challenge, "alice", "correct-password", "INVITE",
        "sip:alice@example.com", "sip:alice@example.com", "", options);

    RequestContext request;
    request.method = "INVITE";
    request.request_uri = "sip:alice@example.com";
    CHECK(engine.authenticate(request, authorization).authenticated);
}

void test_auth_int_and_body_tampering() {
    Harness harness;
    harness.users.add_user("alice", "correct-password");
    DigestPolicy policy;
    policy.require_auth_int = true;
    auto engine = harness.make_engine("voip.example", policy);

    const AuthChallenge challenge = engine.create_challenge();
    CHECK(challenge.header_value.find("qop=\"auth-int\"") !=
          std::string::npos);

    const std::string body = "v=0\r\no=alice 1 1 IN IP4 192.0.2.1\r\n";
    AuthHeaderOptions options;
    options.qop = DigestQop::AuthInt;
    const std::string authorization = make_authorization(
        challenge, "alice", "correct-password", "INVITE",
        "sip:alice@example.com", "sip:alice@example.com", body, options);

    RequestContext request;
    request.method = "INVITE";
    request.request_uri = "sip:alice@example.com";
    request.entity_body = body;
    CHECK(engine.authenticate(request, authorization).authenticated);

    request.entity_body = body + "tampered";
    const AuthResult tampered = engine.authenticate(request, authorization);
    CHECK(!tampered.authenticated);
    CHECK(!tampered.stale);
    CHECK_EQ(tampered.error, AuthError::AuthenticationFailed);

    AuthHeaderOptions downgraded_options;
    downgraded_options.qop = DigestQop::Auth;
    downgraded_options.nc = "00000002";
    const std::string downgraded = make_authorization(
        challenge, "alice", "correct-password", "INVITE",
        "sip:alice@example.com", "sip:alice@example.com", body,
        downgraded_options);
    request.entity_body = body;
    const AuthResult downgrade = engine.authenticate(request, downgraded);
    CHECK(!downgrade.authenticated);
    CHECK_EQ(downgrade.error, AuthError::QopDowngrade);
}

void test_algorithm_and_qop_downgrade_rejection() {
    Harness harness;
    harness.users.add_user("alice", "correct-password");
    auto engine = harness.make_engine("voip.example");
    const AuthChallenge challenge = engine.create_challenge();

    AuthHeaderOptions legacy_options;
    legacy_options.qop = std::nullopt;
    const std::string legacy = make_authorization(
        challenge, "alice", "correct-password", "REGISTER",
        "sip:alice@example.com", "sip:alice@example.com", "",
        legacy_options);

    RequestContext request;
    request.method = "REGISTER";
    request.request_uri = "sip:alice@example.com";
    const AuthResult no_qop = engine.authenticate(request, legacy);
    CHECK(!no_qop.authenticated);
    CHECK(!no_qop.stale);
    CHECK_EQ(no_qop.error, AuthError::QopRequired);

    DigestPolicy permissive_policy;
    permissive_policy.require_qop = false;
    auto permissive_engine =
        harness.make_engine("voip.example", permissive_policy);
    const AuthChallenge permissive_challenge =
        permissive_engine.create_challenge();
    const std::string permissive_legacy = make_authorization(
        permissive_challenge, "alice", "correct-password", "REGISTER",
        "sip:alice@example.com", "sip:alice@example.com", "",
        legacy_options);
    CHECK(permissive_engine.authenticate(request, permissive_legacy)
              .authenticated);

    AuthHeaderOptions md5_options;
    md5_options.algorithm = DigestAlgorithm::Sha256;
    std::string md5 = make_authorization(
        challenge, "alice", "correct-password", "REGISTER",
        "sip:alice@example.com", "sip:alice@example.com", "", md5_options);
    const std::string sha_token = "algorithm=SHA-256";
    const std::size_t algorithm_position = md5.find(sha_token);
    CHECK(algorithm_position != std::string::npos);
    md5.replace(algorithm_position, sha_token.size(), "algorithm=MD5");
    const AuthResult downgraded = engine.authenticate(request, md5);
    CHECK(!downgraded.authenticated);
    CHECK(!downgraded.stale);
    CHECK_EQ(downgraded.error, AuthError::AlgorithmDowngrade);
}

void test_userhash_and_account_lock() {
    Harness harness;
    harness.users.add_user("alice", "alice-password");
    harness.users.add_user("locked-user", "locked-password", true);
    auto engine = harness.make_engine("voip.example");

    const AuthChallenge alice_challenge = engine.create_challenge();
    const std::string alice_hash =
        sip_digest::sha256_hex("alice:voip.example");
    AuthHeaderOptions userhash_options;
    userhash_options.userhash = true;
    const std::string hashed_authorization = make_authorization(
        alice_challenge, alice_hash, "alice-password", "REGISTER",
        "sip:alice@example.com", "sip:alice@example.com", "",
        userhash_options);

    RequestContext request;
    request.method = "REGISTER";
    request.request_uri = "sip:alice@example.com";
    const AuthResult hashed_result =
        engine.authenticate(request, hashed_authorization);
    CHECK(hashed_result.authenticated);
    CHECK_STR_EQ(hashed_result.username, "alice");

    AuthHeaderOptions raw_options;
    raw_options.userhash = false;
    const std::string raw_with_hash_username = make_authorization(
        alice_challenge, alice_hash, "alice-password", "REGISTER",
        "sip:alice@example.com", "sip:alice@example.com", "", raw_options);
    const AuthResult confusion =
        engine.authenticate(request, raw_with_hash_username);
    CHECK(!confusion.authenticated);
    CHECK_EQ(confusion.error, AuthError::UnknownUser);

    const AuthChallenge locked_challenge = engine.create_challenge();
    const std::string locked_hash =
        sip_digest::sha256_hex("locked-user:voip.example");
    const std::string locked_authorization = make_authorization(
        locked_challenge, locked_hash, "locked-password", "REGISTER",
        "sip:locked-user@example.com", "sip:locked-user@example.com", "",
        userhash_options);
    request.request_uri = "sip:locked-user@example.com";
    const AuthResult locked = engine.authenticate(request, locked_authorization);
    CHECK(!locked.authenticated);
    CHECK(!locked.stale);
    CHECK_EQ(locked.error, AuthError::UserLocked);
}

void test_nonce_count_replay_and_format() {
    Harness harness;
    harness.users.add_user("alice", "correct-password");
    auto engine = harness.make_engine("voip.example");
    const AuthChallenge challenge = engine.create_challenge();

    RequestContext request;
    request.method = "INVITE";
    request.request_uri = "sip:alice@example.com";

    AuthHeaderOptions first_options;
    first_options.nc = "00000001";
    const std::string first = make_authorization(
        challenge, "alice", "correct-password", "INVITE",
        "sip:alice@example.com", "sip:alice@example.com", "",
        first_options);
    CHECK(engine.authenticate(request, first).authenticated);

    const AuthResult replay = engine.authenticate(request, first);
    CHECK(!replay.authenticated);
    CHECK(!replay.stale);
    CHECK_EQ(replay.error, AuthError::NonceReplay);

    AuthHeaderOptions zero_options;
    zero_options.nc = "00000000";
    const std::string zero = make_authorization(
        challenge, "alice", "correct-password", "INVITE",
        "sip:alice@example.com", "sip:alice@example.com", "",
        zero_options);
    const AuthResult zero_result = engine.authenticate(request, zero);
    CHECK(!zero_result.authenticated);
    CHECK_EQ(zero_result.error, AuthError::InvalidNonceCount);

    AuthHeaderOptions short_options;
    short_options.nc = "0000001";
    const std::string short_nc = make_authorization(
        challenge, "alice", "correct-password", "INVITE",
        "sip:alice@example.com", "sip:alice@example.com", "",
        short_options);
    CHECK_EQ(engine.authenticate(request, short_nc).error,
             AuthError::InvalidNonceCount);

    AuthHeaderOptions next_options;
    next_options.nc = "00000002";
    const std::string next = make_authorization(
        challenge, "alice", "correct-password", "INVITE",
        "sip:alice@example.com", "sip:alice@example.com", "",
        next_options);
    CHECK(engine.authenticate(request, next).authenticated);
}

void test_nonce_use_limit_and_realm_opaque_binding() {
    Harness harness;
    harness.users.add_user("alice", "correct-password");
    DigestPolicy policy;
    policy.nonce_max_uses = 1;
    auto engine = harness.make_engine("voip.example", policy);
    const AuthChallenge challenge = engine.create_challenge();

    RequestContext request;
    request.method = "INVITE";
    request.request_uri = "sip:alice@example.com";

    AuthHeaderOptions first_options;
    const std::string first = make_authorization(
        challenge, "alice", "correct-password", "INVITE",
        "sip:alice@example.com", "sip:alice@example.com", "",
        first_options);
    CHECK(engine.authenticate(request, first).authenticated);

    AuthHeaderOptions second_options;
    second_options.nc = "00000002";
    const std::string second = make_authorization(
        challenge, "alice", "correct-password", "INVITE",
        "sip:alice@example.com", "sip:alice@example.com", "",
        second_options);
    const AuthResult over_limit = engine.authenticate(request, second);
    CHECK(!over_limit.authenticated);
    CHECK_EQ(over_limit.error, AuthError::NonceUseLimit);

    const AuthChallenge other_challenge = engine.create_challenge();
    AuthHeaderOptions mixed_options;
    std::string mixed = make_authorization(
        challenge, "alice", "correct-password", "INVITE",
        "sip:alice@example.com", "sip:alice@example.com", "",
        mixed_options);
    const std::size_t opaque_position = mixed.find(
        "opaque=" + quote(challenge.opaque));
    CHECK(opaque_position != std::string::npos);
    mixed.replace(opaque_position,
                  ("opaque=" + quote(challenge.opaque)).size(),
                  "opaque=" + quote(other_challenge.opaque));
    const AuthResult opaque_mismatch = engine.authenticate(request, mixed);
    CHECK(!opaque_mismatch.authenticated);
    CHECK(!opaque_mismatch.stale);
    CHECK_EQ(opaque_mismatch.error, AuthError::OpaqueMismatch);
}

void test_stale_is_isolated_from_bad_credentials() {
    Harness harness;
    harness.users.add_user("alice", "correct-password");
    DigestPolicy policy;
    policy.nonce_lifetime = std::chrono::seconds(10);
    policy.stale_grace = std::chrono::seconds(30);
    auto engine = harness.make_engine("voip.example", policy);
    const AuthChallenge challenge = engine.create_challenge();
    harness.clock.now += std::chrono::seconds(11);

    RequestContext request;
    request.method = "INVITE";
    request.request_uri = "sip:alice@example.com";

    AuthHeaderOptions wrong_options;
    const std::string wrong = make_authorization(
        challenge, "alice", "wrong-password", "INVITE",
        "sip:alice@example.com", "sip:alice@example.com", "",
        wrong_options);
    const AuthResult wrong_result = engine.authenticate(request, wrong);
    CHECK(!wrong_result.authenticated);
    CHECK(!wrong_result.stale);
    CHECK_EQ(wrong_result.error, AuthError::AuthenticationFailed);

    AuthHeaderOptions correct_options;
    correct_options.nc = "00000002";
    const std::string correct = make_authorization(
        challenge, "alice", "correct-password", "INVITE",
        "sip:alice@example.com", "sip:alice@example.com", "",
        correct_options);
    const AuthResult stale_result = engine.authenticate(request, correct);
    CHECK(!stale_result.authenticated);
    CHECK(stale_result.stale);
    CHECK_EQ(stale_result.error, AuthError::NonceExpired);

    const AuthChallenge renewed =
        engine.create_challenge(ChallengeHeader::WwwAuthenticate, true);
    CHECK(renewed.stale);
    CHECK(renewed.header_value.find(", stale=TRUE") != std::string::npos);

    AuthChallenge forged_challenge = challenge;
    forged_challenge.nonce = "nonce-never-issued";
    AuthHeaderOptions forged_options;
    forged_options.nc = "00000003";
    const std::string forged = make_authorization(
        forged_challenge, "alice", "correct-password", "INVITE",
        "sip:alice@example.com", "sip:alice@example.com", "",
        forged_options);
    const AuthResult unknown = engine.authenticate(request, forged);
    CHECK(!unknown.authenticated);
    CHECK(!unknown.stale);
    CHECK_EQ(unknown.error, AuthError::NonceUnknown);
}

void test_request_context_binding() {
    Harness harness;
    harness.users.add_user("alice", "correct-password");
    auto engine = harness.make_engine("voip.example");
    const AuthChallenge challenge = engine.create_challenge();

    AuthHeaderOptions options;
    const std::string register_authorization = make_authorization(
        challenge, "alice", "correct-password", "REGISTER",
        "sip:alice@example.com", "sip:alice@example.com", "", options);

    RequestContext request;
    request.method = "INVITE";
    request.request_uri = "sip:alice@example.com";
    const AuthResult method_replay =
        engine.authenticate(request, register_authorization);
    CHECK(!method_replay.authenticated);
    CHECK(!method_replay.stale);
    CHECK_EQ(method_replay.error, AuthError::AuthenticationFailed);

    const std::string uri_authorization = make_authorization(
        challenge, "alice", "correct-password", "REGISTER",
        "sip:alice@example.com", "sip:bob@example.com", "", options);
    request.method = "REGISTER";
    const AuthResult uri_replay =
        engine.authenticate(request, uri_authorization);
    CHECK(!uri_replay.authenticated);
    CHECK(!uri_replay.stale);
    CHECK_EQ(uri_replay.error, AuthError::UriMismatch);
}

void test_realm_mixing_and_header_scheme() {
    Harness harness;
    harness.users.add_user("alice", "correct-password");
    auto realm_one = harness.make_engine("realm-one");
    auto realm_two = harness.make_engine("realm-two");

    const AuthChallenge challenge = realm_two.create_challenge();
    RequestContext request;
    request.method = "REGISTER";
    request.request_uri = "sip:alice@example.com";
    AuthHeaderOptions options;
    const std::string cross_realm = make_authorization(
        challenge, "alice", "correct-password", "REGISTER",
        "sip:alice@example.com", "sip:alice@example.com", "", options);
    const AuthResult realm_result =
        realm_one.authenticate(request, cross_realm);
    CHECK(!realm_result.authenticated);
    CHECK(!realm_result.stale);
    CHECK_EQ(realm_result.error, AuthError::RealmMismatch);

    const AuthResult basic =
        realm_one.authenticate(request, "Basic dXNlcjpwYXNz");
    CHECK(!basic.authenticated);
    CHECK_EQ(basic.error, AuthError::UnsupportedScheme);

    const AuthResult duplicate_parameter = realm_one.authenticate(
        request,
        "Digest username=\"alice\", username=\"mallory\", realm=\"realm-one\"");
    CHECK(!duplicate_parameter.authenticated);
    CHECK_EQ(duplicate_parameter.error, AuthError::MalformedCredentials);
}

struct TestCase {
    const char* name;
    std::function<void()> function;
};

}  // namespace

int main() {
    const TestCase tests[] = {
        {"sha256_vectors", test_sha256_vectors},
        {"digest_response_vectors", test_digest_response_vectors},
        {"sha256_auth_and_uri_normalization",
         test_sha256_auth_and_uri_normalization},
        {"sha256_sess", test_sha256_sess},
        {"auth_int_and_body_tampering", test_auth_int_and_body_tampering},
        {"algorithm_and_qop_downgrade_rejection",
         test_algorithm_and_qop_downgrade_rejection},
        {"userhash_and_account_lock", test_userhash_and_account_lock},
        {"nonce_count_replay_and_format",
         test_nonce_count_replay_and_format},
        {"nonce_use_limit_and_realm_opaque_binding",
         test_nonce_use_limit_and_realm_opaque_binding},
        {"stale_is_isolated_from_bad_credentials",
         test_stale_is_isolated_from_bad_credentials},
        {"request_context_binding", test_request_context_binding},
        {"realm_mixing_and_header_scheme", test_realm_mixing_and_header_scheme},
    };

    std::size_t passed = 0U;
    for (const TestCase& test : tests) {
        try {
            test.function();
            std::cout << "[PASS] " << test.name << '\n';
            ++passed;
        } catch (const std::exception& error) {
            std::cerr << "[FAIL] " << test.name << ": " << error.what()
                      << '\n';
        }
    }

    std::cout << passed << "/" << sizeof(tests) / sizeof(tests[0])
              << " tests passed\n";
    return passed == sizeof(tests) / sizeof(tests[0]) ? 0 : 1;
}
