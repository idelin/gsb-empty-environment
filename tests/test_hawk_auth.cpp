// hawk_auth 单元测试: 自带极简断言框架, 无外部测试依赖。
// 覆盖: 密码学向量、严格解析、带负载验签、换行注入拦截、
//       重放拒绝、时间漂移校正、签名/验签往返与并发重放。

#include "hawk/hawk_auth.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define EXPECT_TRUE(cond)                                                                    \
    do {                                                                                     \
        ++g_checks;                                                                          \
        if (!(cond)) {                                                                       \
            ++g_failures;                                                                    \
            std::printf("FAIL %s:%d: EXPECT_TRUE(%s)\n", __FILE__, __LINE__, #cond);        \
        }                                                                                    \
    } while (0)

#define EXPECT_EQ(actual, expected)                                                          \
    do {                                                                                     \
        ++g_checks;                                                                          \
        const auto& actual_value = (actual);                                                 \
        const auto& expected_value = (expected);                                             \
        if (!(actual_value == expected_value)) {                                             \
            ++g_failures;                                                                    \
            std::printf("FAIL %s:%d: EXPECT_EQ(%s, %s)\n", __FILE__, __LINE__, #actual,     \
                        #expected);                                                          \
        }                                                                                    \
    } while (0)

#define EXPECT_STR_EQ(actual, expected)                                                      \
    do {                                                                                     \
        ++g_checks;                                                                          \
        std::string actual_text = (actual);                                                  \
        std::string expected_text = (expected);                                              \
        if (actual_text != expected_text) {                                                  \
            ++g_failures;                                                                    \
            std::printf("FAIL %s:%d: STR %s != %s\n  actual   = [%s]\n  expected = [%s]\n", \
                        __FILE__, __LINE__, #actual, #expected, actual_text.c_str(),         \
                        expected_text.c_str());                                              \
        }                                                                                    \
    } while (0)

#define EXPECT_ERR(result_ref, wanted)                                                       \
    do {                                                                                     \
        ++g_checks;                                                                          \
        const hawk::VerifyResult& check_result = (result_ref);                               \
        if (check_result.error != hawk::HawkError::wanted) {                                 \
            ++g_failures;                                                                    \
            std::printf("FAIL %s:%d: error %s != %s (detail: %s)\n", __FILE__, __LINE__,    \
                        hawk::errorToString(check_result.error), #wanted,                     \
                        check_result.detail.c_str());                                        \
        }                                                                                    \
    } while (0)

#define EXPECT_PARSE_ERROR(header_text, wanted)                                              \
    do {                                                                                     \
        ++g_checks;                                                                          \
        hawk::HeaderFields parsed_fields;                                                    \
        hawk::HawkError parsed_error = hawk::HawkError::Ok;                                  \
        std::string parsed_detail;                                                            \
        const bool parsed_ok = hawk::parseAuthorizationHeader(                              \
            (header_text), parsed_fields, parsed_error, parsed_detail);                       \
        if (parsed_ok || parsed_error != hawk::HawkError::wanted) {                          \
            ++g_failures;                                                                    \
            std::printf("FAIL %s:%d: parse(%s) ok=%d error=%s want=%s detail=%s\n",          \
                        __FILE__, __LINE__, #header_text, parsed_ok ? 1 : 0,                \
                        hawk::errorToString(parsed_error), #wanted,                            \
                        parsed_detail.c_str());                                              \
        }                                                                                    \
    } while (0)

std::string toHex(const hawk::Sha256Digest& digest) {
    static const char kHex[] = "0123456789abcdef";
    std::string result;
    result.resize(digest.size() * 2);
    for (std::size_t i = 0; i < digest.size(); ++i) {
        result[i * 2 + 0] = kHex[digest[i] >> 4];
        result[i * 2 + 1] = kHex[digest[i] & 0x0F];
    }
    return result;
}

std::string base64DecodeString(const std::string& encoded) {
    std::vector<std::uint8_t> decoded;
    EXPECT_TRUE(hawk::base64Decode(encoded, decoded));
    return std::string(reinterpret_cast<const char*>(decoded.data()),
                       decoded.size());
}

// ---------------------------------------------------------------------------
// 固定测试向量 (由 Node.js crypto / OpenSSL 独立计算, 与 Hawk 规范格式对齐)
// ---------------------------------------------------------------------------

constexpr const char* kKey = "super-secret-hawk-key-2026";

constexpr const char* kGetHeader =
    "Hawk id=\"client-42\", ts=\"1700000000\", nonce=\"nonce-get-0001\", "
    "mac=\"jG6gcwY8KudzXxsjev4jBACR+apDhOtBx9lPSpyc+cU=\", "
    "ext=\"trace=abc123\"";

constexpr const char* kGetNormalized =
    "hawk.1.header\n"
    "1700000000\n"
    "nonce-get-0001\n"
    "GET\n"
    "/api/v1/widgets?color=blue&limit=10\n"
    "gateway.example.com\n"
    "443\n"
    "\n"
    "trace=abc123\n";

constexpr const char* kGetMac =
    "jG6gcwY8KudzXxsjev4jBACR+apDhOtBx9lPSpyc+cU=";

constexpr const char* kPostBody =
    "{\"order_id\":42,\"items\":[{\"sku\":\"A1\",\"qty\":2}],"
    "\"note\":\"Hawk test\"}";
constexpr const char* kPostContentType = "application/json; charset=utf-8";
constexpr const char* kPostPayloadNormalized =
    "hawk.1.payload\n"
    "application/json\n"
    "{\"order_id\":42,\"items\":[{\"sku\":\"A1\",\"qty\":2}],"
    "\"note\":\"Hawk test\"}";
constexpr const char* kPostHash =
    "ERGrzXKAmVN3urjpPzuZMEX/CdtxDwVGes4fP/eu1ag=";
constexpr const char* kPostMac =
    "g6UYKsJ8TXZV/uKdXARPRDzI/8ljGa5n1T50pFR48Qk=";

constexpr const char* kPostHeader =
    "Hawk id=\"client-99\", ts=\"1700000100\", nonce=\"nonce-post-0002\", "
    "mac=\"g6UYKsJ8TXZV/uKdXARPRDzI/8ljGa5n1T50pFR48Qk=\", "
    "hash=\"ERGrzXKAmVN3urjpPzuZMEX/CdtxDwVGes4fP/eu1ag=\", "
    "ext=\"svc=orders;region=cn\"";

constexpr const char* kDriftTsm =
    "pbzf2OjhfMV7ER10KCfxfPXqXMjeRv+C67gikjlR7BE=";
constexpr const char* kDriftChallenge =
    "Hawk ts=\"1700000500\", tsm=\"pbzf2OjhfMV7ER10KCfxfPXqXMjeRv+C67gikjlR7BE=\"";

hawk::RequestContext makeGetContext() {
    hawk::RequestContext context;
    context.method = "GET";
    context.uri = "/api/v1/widgets?color=blue&limit=10";
    context.host = "gateway.example.com";
    context.port = "443";
    return context;
}

hawk::RequestContext makePostContext() {
    hawk::RequestContext context;
    context.method = "POST";
    context.uri = "/api/v1/orders";
    context.host = "api.example.com";
    context.port = "443";
    context.contentType = kPostContentType;
    context.body = kPostBody;
    return context;
}

std::optional<hawk::Credential> resolveTestClient(const std::string& id) {
    if (id == "client-42" || id == "client-99") {
        return hawk::Credential{id, kKey};
    }
    return std::nullopt;
}

std::shared_ptr<hawk::Verifier> makeVerifier(
    std::int64_t skewSeconds = 60, std::int64_t replayTtlSeconds = 300,
    std::shared_ptr<hawk::ReplayCache> cache = nullptr) {
    hawk::VerifierConfig config;
    config.timestampSkewSec = skewSeconds;
    config.replayTtlSec = replayTtlSeconds;
    if (!cache) {
        cache = std::make_shared<hawk::ReplayCache>(replayTtlSeconds);
    }
    return std::make_shared<hawk::Verifier>(resolveTestClient, config, cache);
}

// ---------------------------------------------------------------------------
// 测试用例
// ---------------------------------------------------------------------------

void test_crypto_primitives() {
    EXPECT_STR_EQ(hawk::base64Encode(hawk::sha256("")),
                  "47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSuFU=");
    EXPECT_STR_EQ(toHex(hawk::sha256("abc")),
                  "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EXPECT_STR_EQ(hawk::base64Encode(hawk::sha256("abc")),
                  "ungWv48Bz+pBQUDeXa4iI7ADYaOWF3qctBD/YfIAFa0=");

    const hawk::Sha256Digest rfcHmac =
        hawk::hmacSha256("key", "The quick brown fox jumps over the lazy dog");
    EXPECT_STR_EQ(toHex(rfcHmac),
                  "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8");
    EXPECT_STR_EQ(hawk::base64Encode(rfcHmac),
                  "97yD9DBThCSxMpjmqm+xQ+9NWaFJRhdZl0edvC0aPNg=");

    std::vector<std::uint8_t> byteSequence(32);
    for (std::size_t i = 0; i < byteSequence.size(); ++i) {
        byteSequence[i] = static_cast<std::uint8_t>(i);
    }
    EXPECT_STR_EQ(hawk::base64Encode(byteSequence.data(), byteSequence.size()),
                  "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=");

    EXPECT_STR_EQ(hawk::base64Encode(reinterpret_cast<const std::uint8_t*>(
                                         static_cast<const void*>("Man")),
                                     3),
                  "TWFu");
    EXPECT_STR_EQ(base64DecodeString("TWFu"), "Man");
    EXPECT_STR_EQ(base64DecodeString("TWE="), "Ma");
    EXPECT_STR_EQ(base64DecodeString("TQ=="), "M");
    EXPECT_STR_EQ(base64DecodeString("aGVsbG8="), "hello");

    std::vector<std::uint8_t> decoded;
    EXPECT_TRUE(!hawk::base64Decode("A", decoded));
    EXPECT_TRUE(!hawk::base64Decode("AB", decoded));
    EXPECT_TRUE(!hawk::base64Decode("ABC", decoded));
    EXPECT_TRUE(!hawk::base64Decode("TWE!", decoded));
    EXPECT_TRUE(!hawk::base64Decode("A===", decoded));
    EXPECT_TRUE(hawk::base64Decode("", decoded) && decoded.empty());

    std::vector<std::uint8_t> allBytes(256);
    for (int i = 0; i < 256; ++i) {
        allBytes[i] = static_cast<std::uint8_t>(i);
    }
    const std::string allEncoded =
        hawk::base64Encode(allBytes.data(), allBytes.size());
    std::vector<std::uint8_t> allDecoded;
    EXPECT_TRUE(hawk::base64Decode(allEncoded, allDecoded));
    EXPECT_EQ(allDecoded.size(), allBytes.size());
    EXPECT_TRUE(std::memcmp(allDecoded.data(), allBytes.data(), 256) == 0);

    const hawk::Sha256Digest digestA = hawk::sha256("a");
    const hawk::Sha256Digest digestA2 = hawk::sha256("a");
    const hawk::Sha256Digest digestB = hawk::sha256("b");
    EXPECT_TRUE(hawk::constantTimeEqual(digestA.data(), digestA2.data(), 32));
    EXPECT_TRUE(!hawk::constantTimeEqual(digestA.data(), digestB.data(), 32));
}

void test_content_type_main_type() {
    EXPECT_STR_EQ(hawk::mainContentType("application/json; charset=utf-8"),
                  "application/json");
    EXPECT_STR_EQ(hawk::mainContentType("Application/JSON ; charset=UTF-8"),
                  "application/json");
    EXPECT_STR_EQ(hawk::mainContentType("text/plain"), "text/plain");
    EXPECT_STR_EQ(hawk::mainContentType("  application/xml  "),
                  "application/xml");
    EXPECT_STR_EQ(hawk::mainContentType(""), "");
}

void test_parser_accepts_well_formed() {
    hawk::HeaderFields fields;
    hawk::HawkError error = hawk::HawkError::Ok;
    std::string detail;
    EXPECT_TRUE(hawk::parseAuthorizationHeader(kGetHeader, fields, error,
                                                detail));
    EXPECT_STR_EQ(fields.id, "client-42");
    EXPECT_STR_EQ(fields.ts, "1700000000");
    EXPECT_STR_EQ(fields.nonce, "nonce-get-0001");
    EXPECT_STR_EQ(fields.mac, kGetMac);
    EXPECT_STR_EQ(fields.ext, "trace=abc123");
    EXPECT_TRUE(fields.hash.empty());

    std::string normalized;
    EXPECT_TRUE(hawk::buildHeaderNormalized(fields, makeGetContext(),
                                            normalized, error));
    EXPECT_STR_EQ(normalized, kGetNormalized);
    EXPECT_STR_EQ(hawk::base64Encode(hawk::hmacSha256(kKey, normalized)),
                  kGetMac);

    hawk::HeaderFields postFields;
    EXPECT_TRUE(hawk::parseAuthorizationHeader(kPostHeader, postFields, error,
                                               detail));
    EXPECT_STR_EQ(postFields.id, "client-99");
    EXPECT_STR_EQ(postFields.hash, kPostHash);
    EXPECT_STR_EQ(postFields.mac, kPostMac);
    EXPECT_STR_EQ(hawk::buildPayloadNormalized(makePostContext()),
                  kPostPayloadNormalized);
    EXPECT_STR_EQ(
        hawk::base64Encode(hawk::sha256(kPostPayloadNormalized)), kPostHash);

    // 多余空白与属性周围 OWS 必须被容忍。
    const std::string spaced =
        "Hawk  id = \"client-42\" , ts = \"1700000000\" , "
        "nonce = \"nonce-get-0001\" , mac = \"" +
        std::string(kGetMac) + "\" , ext = \"trace=abc123\"";
    hawk::HeaderFields spacedFields;
    EXPECT_TRUE(hawk::parseAuthorizationHeader(spaced, spacedFields, error,
                                               detail));
    EXPECT_STR_EQ(spacedFields.id, "client-42");
    EXPECT_STR_EQ(spacedFields.mac, kGetMac);

    // 方案名大小写不敏感 (HTTP token 规则): 小写 hawk 必须可解析。
    hawk::HeaderFields lowerSchemeFields;
    EXPECT_TRUE(hawk::parseAuthorizationHeader(
        "hawk id=\"client-42\", ts=\"1700000000\", nonce=\"n\", mac=\"m\"",
        lowerSchemeFields, error, detail));
    EXPECT_STR_EQ(lowerSchemeFields.id, "client-42");
}

void test_parser_rejects_malformed() {
    EXPECT_PARSE_ERROR(
        "Hawk id=\"a\", id=\"b\", ts=\"1\", nonce=\"n\", mac=\"m\"",
        DuplicateAttribute);
    EXPECT_PARSE_ERROR(
        "Hawk id=\"a\", ts=\"1\", nonce=\"n\", mac=\"m1\", mac=\"m2\"",
        DuplicateAttribute);
    EXPECT_PARSE_ERROR(
        "Hawk id=\"a\", ts=\"1\", nonce=\"n\", mac=\"m\", ext=\"x\", ext=\"y\"",
        DuplicateAttribute);
    EXPECT_PARSE_ERROR("Hawk id=\"abc", UnterminatedQuote);
    EXPECT_PARSE_ERROR(
        "Hawk id=\"a\", ts=\"1\", nonce=\"n\", mac=\"m", UnterminatedQuote);
    EXPECT_PARSE_ERROR(
        "Hawk id=\"a\x01y\", ts=\"1\", nonce=\"n\", mac=\"m\"",
        IllegalControlCharacter);
    EXPECT_PARSE_ERROR(
        "Hawk id=\"a\", ts=\"1\", nonce=\"n\", mac=\"m\", ext=\"x\ny\"",
        IllegalControlCharacter);
    EXPECT_PARSE_ERROR(
        "Hawk id=\"a\", ts=\"1\", nonce=\"n\", mac=\"m\", ext=\"x\ry\"",
        IllegalControlCharacter);

    std::string nulHeader = "Hawk id=\"a";
    nulHeader.push_back('\0');
    nulHeader += "b\", ts=\"1\", nonce=\"n\", mac=\"m\"";
    EXPECT_PARSE_ERROR(nulHeader, IllegalControlCharacter);

    EXPECT_PARSE_ERROR("Basic dXNlcjpwYXNz", UnsupportedScheme);
    EXPECT_PARSE_ERROR("Hawk2 id=\"a\", ts=\"1\", nonce=\"n\", mac=\"m\"",
                        UnsupportedScheme);
    EXPECT_PARSE_ERROR("NotAHawk header", UnsupportedScheme);
    EXPECT_PARSE_ERROR("Hawk", MalformedHeader);
    EXPECT_PARSE_ERROR("Hawk   ", MalformedHeader);
    EXPECT_PARSE_ERROR("Hawk id=abc, ts=\"1\", nonce=\"n\", mac=\"m\"",
                        MalformedHeader);
    EXPECT_PARSE_ERROR("Hawk id=\"a\", ts=\"1\", nonce=\"n\"",
                        MissingAttribute);
    EXPECT_PARSE_ERROR("Hawk id=\"a\", ts=\"1\", nonce=\"n\", mac=\"m\",",
                        MalformedHeader);
    // 注意: ts="bad" 在语法解析层合法, 其语义校验 (InvalidTimestamp)
    // 由 Verifier 完成, 见 test_verify_get_vector_and_tampering。
}

void test_verify_get_vector_and_tampering() {
    auto verifier = makeVerifier();
    const hawk::VerifyResult ok =
        verifier->verify(kGetHeader, makeGetContext(), 1700000050);
    EXPECT_TRUE(ok.ok);
    EXPECT_ERR(ok, Ok);
    EXPECT_STR_EQ(ok.fields.id, "client-42");

    // 时间窗边界: |now-ts| == skew 允许 (Hawk 使用严格大于判断)。
    auto boundary = makeVerifier();
    const hawk::VerifyResult boundaryResult =
        boundary->verify(kGetHeader, makeGetContext(), 1700000060);
    EXPECT_TRUE(boundaryResult.ok);
    EXPECT_ERR(boundaryResult, Ok);

    // 空 Authorization 头。
    auto emptyVerifier = makeVerifier();
    EXPECT_ERR(emptyVerifier->verify("", makeGetContext(), 1700000050),
               NoAuthorizationHeader);

    // 篡改 mac (换成合法 Base64 但内容全零) -> BadMac。
    std::string tamperedMacHeader = kGetHeader;
    const std::size_t macPos = tamperedMacHeader.find("mac=\"") + 5;
    std::string wrongMac(43, 'A');
    wrongMac.push_back('=');
    tamperedMacHeader.replace(macPos, std::strlen(kGetMac), wrongMac);
    EXPECT_ERR(makeVerifier()->verify(tamperedMacHeader, makeGetContext(),
                                      1700000050),
               BadMac);

    // 错误密钥 -> BadMac。
    hawk::Verifier wrongKeyVerifier(
        [](const std::string&) -> std::optional<hawk::Credential> {
            return hawk::Credential{"client-42", "a-different-key"};
        },
        hawk::VerifierConfig{}, std::make_shared<hawk::ReplayCache>(300));
    EXPECT_ERR(wrongKeyVerifier.verify(kGetHeader, makeGetContext(),
                                       1700000050),
               BadMac);

    // 未知 id -> UnknownClient (id 不参与规范化串, 仅用于查密钥)。
    std::string ghostHeader = kGetHeader;
    const std::string clientIdToken = "\"client-42\"";
    ghostHeader.replace(ghostHeader.find(clientIdToken), clientIdToken.size(),
                        "\"ghost-client\"");
    EXPECT_ERR(makeVerifier()->verify(ghostHeader, makeGetContext(),
                                      1700000050),
               UnknownClient);

    // 篡改 uri / host 会改变规范化串 -> BadMac。
    hawk::RequestContext changedUri = makeGetContext();
    changedUri.uri = "/api/v1/widgets?color=blue&limit=99";
    EXPECT_ERR(makeVerifier()->verify(kGetHeader, changedUri, 1700000050),
               BadMac);
    hawk::RequestContext changedHost = makeGetContext();
    changedHost.host = "evil.example.com";
    EXPECT_ERR(makeVerifier()->verify(kGetHeader, changedHost, 1700000050),
               BadMac);

    // ts 非数字 -> InvalidTimestamp。
    const std::string badTsHeader =
        "Hawk id=\"client-42\", ts=\"not-a-number\", nonce=\"n\", "
        "mac=\"" +
        std::string(kGetMac) + "\"";
    EXPECT_ERR(makeVerifier()->verify(badTsHeader, makeGetContext(),
                                      1700000050),
               InvalidTimestamp);
}

void test_verify_payload_signature() {
    auto verifier = makeVerifier();
    const hawk::VerifyResult result =
        verifier->verify(kPostHeader, makePostContext(), 1700000150);
    EXPECT_TRUE(result.ok);
    EXPECT_ERR(result, Ok);

    // Content-Type 带参数、大小写与空白差异必须归约到同一主类型。
    hawk::RequestContext tolerantContentType = makePostContext();
    tolerantContentType.contentType = "Application/JSON ; charset=UTF-8";
    EXPECT_TRUE(makeVerifier()->verify(kPostHeader, tolerantContentType,
                                       1700000150).ok);

    // 请求体被篡改 -> 负载摘要不匹配 (头 MAC 仍有效, 故定位到 BadPayloadHash)。
    hawk::RequestContext tamperedBody = makePostContext();
    tamperedBody.body =
        "{\"order_id\":43,\"items\":[],\"note\":\"Hawk test\"}";
    EXPECT_ERR(makeVerifier()->verify(kPostHeader, tamperedBody, 1700000150),
               BadPayloadHash);

    // Content-Type 主类型被替换 -> 负载摘要不匹配。
    hawk::RequestContext tamperedContentType = makePostContext();
    tamperedContentType.contentType = "text/plain";
    EXPECT_ERR(makeVerifier()->verify(kPostHeader, tamperedContentType,
                                      1700000150),
               BadPayloadHash);

    // 无 hash 字段的请求按 Hawk 规则仍可通过 (负载摘要是可选的)。
    hawk::RequestContext emptyRequest;
    emptyRequest.method = "POST";
    emptyRequest.uri = "/ingest";
    emptyRequest.host = "collector.example.com";
    emptyRequest.port = "443";
    hawk::SignOptions options;
    options.timestampSec = 1800000000;
    options.nonce = "nonce-empty-body";
    const hawk::SignResult signedEmpty =
        hawk::signRequest(hawk::Credential{"client-42", kKey}, emptyRequest,
                          options);
    EXPECT_TRUE(signedEmpty.ok);
    EXPECT_TRUE(makeVerifier()->verify(signedEmpty.header, emptyRequest,
                                       1800000010).ok);
}

void test_newline_injection_blocked() {
    hawk::HeaderFields fields;
    hawk::HawkError error = hawk::HawkError::Ok;
    std::string detail;
    EXPECT_TRUE(hawk::parseAuthorizationHeader(kGetHeader, fields, error,
                                              detail));

    std::string normalized;

    // 直接对规范化构造器注入 uri 换行 -> NewlineInjection。
    hawk::RequestContext injectedUri = makeGetContext();
    injectedUri.uri = std::string("/api/widgets\nGET /admin HTTP/1.1\n"
                                 "X-Injected: yes");
    EXPECT_TRUE(!hawk::buildHeaderNormalized(fields, injectedUri, normalized,
                                            error));
    EXPECT_EQ(error, hawk::HawkError::NewlineInjection);

    // 通过 ext 注入 CRLF 伪造额外规范行 -> NewlineInjection。
    hawk::HeaderFields injectedExt = fields;
    injectedExt.ext = std::string("trace=ok\r\n"
                                  "hawk.1.header\r\n"
                                  "forged-line");
    EXPECT_TRUE(!hawk::buildHeaderNormalized(injectedExt, makeGetContext(),
                                            normalized, error));
    EXPECT_EQ(error, hawk::HawkError::NewlineInjection);

    // method / host 字段同样防护。
    hawk::RequestContext injectedMethod = makeGetContext();
    injectedMethod.method = "GET\nPOST";
    EXPECT_TRUE(!hawk::buildHeaderNormalized(fields, injectedMethod,
                                            normalized, error));
    EXPECT_EQ(error, hawk::HawkError::NewlineInjection);

    // 端到端: uri 注入在 MAC 核验之前被拦截。
    EXPECT_ERR(makeVerifier()->verify(kGetHeader, injectedUri, 1700000050),
               NewlineInjection);

    // 端到端: 原始 Authorization 头 ext 内含字面 LF -> 严格解析拒绝。
    const std::string rawInjectedHeader =
        "Hawk id=\"client-42\", ts=\"1700000000\", nonce=\"nonce-get-0001\", "
        "mac=\"" +
        std::string(kGetMac) + "\", ext=\"trace=ok\nforged\"";
    EXPECT_PARSE_ERROR(rawInjectedHeader, IllegalControlCharacter);
    EXPECT_TRUE(!makeVerifier()->verify(rawInjectedHeader, makeGetContext(),
                                        1700000050)
                     .ok);

    // 签名路径同样不允许产出含换行的规范化串。
    hawk::SignOptions signOptions;
    signOptions.timestampSec = 1;
    signOptions.nonce = "n";
    hawk::RequestContext badSignContext = makeGetContext();
    badSignContext.uri = "/a\nb";
    const hawk::SignResult badSign =
        hawk::signRequest(hawk::Credential{"client-42", kKey},
                          badSignContext, signOptions);
    EXPECT_TRUE(!badSign.ok);
    EXPECT_EQ(badSign.error, hawk::HawkError::NewlineInjection);
}

void test_replay_protection() {
    auto cache = std::make_shared<hawk::ReplayCache>(300);
    auto verifier = makeVerifier(60, 300, cache);

    const hawk::VerifyResult first =
        verifier->verify(kGetHeader, makeGetContext(), 1700000050);
    EXPECT_TRUE(first.ok);
    EXPECT_ERR(first, Ok);

    // 同一 (id, ts, nonce) 在窗口内重放 -> ReplayDetected。
    EXPECT_ERR(verifier->verify(kGetHeader, makeGetContext(), 1700000051),
               ReplayDetected);
    EXPECT_ERR(verifier->verify(kGetHeader, makeGetContext(), 1700000059),
               ReplayDetected);
    EXPECT_EQ(cache->size(), 1U);

    // 不同 nonce (重新签名) 视为新请求。
    hawk::SignOptions options;
    options.timestampSec = 1700000050;
    options.nonce = "nonce-get-0002";
    options.ext = "trace=abc123";
    const hawk::SignResult nextRequest =
        hawk::signRequest(hawk::Credential{"client-42", kKey}, makeGetContext(),
                          options);
    EXPECT_TRUE(nextRequest.ok);
    EXPECT_TRUE(verifier->verify(nextRequest.header, makeGetContext(),
                                 1700000050).ok);
    EXPECT_EQ(cache->size(), 2U);

    // 缓存 TTL 过期后同一三元组可再次通过。
    hawk::ReplayCache ttlCache(10);
    EXPECT_TRUE(ttlCache.checkAndInsert("id", "1", "n", 0));
    EXPECT_TRUE(!ttlCache.checkAndInsert("id", "1", "n", 9));
    EXPECT_TRUE(ttlCache.checkAndInsert("id", "1", "n", 10));
    EXPECT_TRUE(!ttlCache.checkAndInsert("id", "1", "n", 15));
    EXPECT_EQ(ttlCache.size(), 1U);
    ttlCache.prune(100);
    EXPECT_EQ(ttlCache.size(), 0U);

    // 三元组任一字段不同即不同条目。
    EXPECT_TRUE(ttlCache.checkAndInsert("id", "1", "n", 0));
    EXPECT_TRUE(ttlCache.checkAndInsert("id", "2", "n", 0));
    EXPECT_TRUE(ttlCache.checkAndInsert("id", "1", "n2", 0));
    EXPECT_EQ(ttlCache.size(), 3U);
    ttlCache.clear();
    EXPECT_EQ(ttlCache.size(), 0U);
}

void test_timestamp_drift_correction() {
    auto verifier = makeVerifier(60, 300);
    const hawk::VerifyResult drift =
        verifier->verify(kGetHeader, makeGetContext(), 1700000500);
    EXPECT_TRUE(!drift.ok);
    EXPECT_ERR(drift, TimestampOutOfWindow);
    EXPECT_STR_EQ(drift.serverTimestamp, "1700000500");
    EXPECT_STR_EQ(drift.timestampMac, kDriftTsm);
    EXPECT_STR_EQ(drift.wwwAuthenticate, kDriftChallenge);
    EXPECT_STR_EQ(hawk::buildTimestampChallenge(1700000500, kKey),
                  kDriftChallenge);

    // 超窗 1 秒: 挑战头使用本次服务端时钟并携带正确 tsm。
    const hawk::VerifyResult driftOne =
        makeVerifier()->verify(kGetHeader, makeGetContext(), 1700000061);
    EXPECT_ERR(driftOne, TimestampOutOfWindow);
    EXPECT_STR_EQ(driftOne.serverTimestamp, "1700000061");
    const std::string expectedTsm = hawk::base64Encode(
        hawk::hmacSha256(kKey, "hawk.1.ts\n1700000061\n"));
    EXPECT_STR_EQ(driftOne.timestampMac, expectedTsm);

    // 未知 id 无法用服务端密钥生成 tsm -> UnknownClient (不返回挑战头)。
    std::string ghostHeader = kGetHeader;
    const std::string driftClientIdToken = "\"client-42\"";
    ghostHeader.replace(ghostHeader.find(driftClientIdToken),
                        driftClientIdToken.size(), "\"ghost-client\"");
    const hawk::VerifyResult ghostDrift =
        makeVerifier()->verify(ghostHeader, makeGetContext(), 1700000500);
    EXPECT_ERR(ghostDrift, UnknownClient);
    EXPECT_TRUE(ghostDrift.wwwAuthenticate.empty());

    // 漂移校正闭环: 客户端按挑战 ts 重新签名, 服务端在该时钟下验证通过。
    hawk::SignOptions correctedOptions;
    correctedOptions.timestampSec = 1700000500;
    correctedOptions.nonce = "nonce-corrected-0001";
    const hawk::SignResult corrected = hawk::signRequest(
        hawk::Credential{"client-42", kKey}, makeGetContext(),
        correctedOptions);
    EXPECT_TRUE(corrected.ok);
    const hawk::VerifyResult correctedResult =
        makeVerifier()->verify(corrected.header, makeGetContext(), 1700000500);
    EXPECT_TRUE(correctedResult.ok);
    EXPECT_ERR(correctedResult, Ok);
}

void test_signer_matches_reference_vectors() {
    // GET: 签名器产出必须与 Node/OpenSSL 推导的官方格式向量逐字节一致。
    hawk::SignOptions getOptions;
    getOptions.timestampSec = 1700000000;
    getOptions.nonce = "nonce-get-0001";
    getOptions.ext = "trace=abc123";
    const hawk::SignResult getSigned = hawk::signRequest(
        hawk::Credential{"client-42", kKey}, makeGetContext(), getOptions);
    EXPECT_TRUE(getSigned.ok);
    EXPECT_STR_EQ(getSigned.normalized, kGetNormalized);
    EXPECT_STR_EQ(getSigned.macBase64, kGetMac);
    EXPECT_STR_EQ(getSigned.header, kGetHeader);

    // POST + 负载摘要: 复现完整带 hash 的参考头。
    hawk::SignOptions postOptions;
    postOptions.timestampSec = 1700000100;
    postOptions.nonce = "nonce-post-0002";
    postOptions.ext = "svc=orders;region=cn";
    postOptions.computePayloadHash = true;
    const hawk::SignResult postSigned = hawk::signRequest(
        hawk::Credential{"client-99", kKey}, makePostContext(), postOptions);
    EXPECT_TRUE(postSigned.ok);
    EXPECT_STR_EQ(postSigned.payloadNormalized, kPostPayloadNormalized);
    EXPECT_STR_EQ(postSigned.hashBase64, kPostHash);
    EXPECT_STR_EQ(postSigned.macBase64, kPostMac);
    EXPECT_STR_EQ(postSigned.header, kPostHeader);

    // 随机 nonce 可解码为 12 字节。
    const std::string randomNonce = hawk::generateNonce(12);
    std::vector<std::uint8_t> nonceBytes;
    EXPECT_TRUE(hawk::base64Decode(randomNonce, nonceBytes));
    EXPECT_EQ(nonceBytes.size(), 12U);
}

void test_concurrent_replay_and_distinct_requests() {
    // 16 个线程并发重放同一合法请求: 恰好 1 次成功, 其余全部 ReplayDetected。
    auto replayCache = std::make_shared<hawk::ReplayCache>(300);
    auto verifier = makeVerifier(60, 300, replayCache);
    constexpr int kThreadCount = 16;
    std::atomic<int> okCount{0};
    std::atomic<int> replayCount{0};
    std::atomic<int> otherCount{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < kThreadCount; ++i) {
        threads.emplace_back([&]() {
            const hawk::VerifyResult result =
                verifier->verify(kGetHeader, makeGetContext(), 1700000050);
            if (result.ok) {
                okCount.fetch_add(1, std::memory_order_relaxed);
            } else if (result.error == hawk::HawkError::ReplayDetected) {
                replayCount.fetch_add(1, std::memory_order_relaxed);
            } else {
                otherCount.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(okCount.load(), 1);
    EXPECT_EQ(replayCount.load(), kThreadCount - 1);
    EXPECT_EQ(otherCount.load(), 0);
    EXPECT_EQ(replayCache->size(), 1U);

    // 16 个不同 nonce 的请求并发校验应全部成功且缓存登记 16 条。
    auto distinctCache = std::make_shared<hawk::ReplayCache>(300);
    auto distinctVerifier = makeVerifier(60, 300, distinctCache);
    std::vector<std::string> headers;
    headers.reserve(kThreadCount);
    for (int i = 0; i < kThreadCount; ++i) {
        hawk::SignOptions options;
        options.timestampSec = 1700000050;
        options.nonce = "concurrent-nonce-" + std::to_string(i);
        const hawk::SignResult signedRequest = hawk::signRequest(
            hawk::Credential{"client-42", kKey}, makeGetContext(), options);
        EXPECT_TRUE(signedRequest.ok);
        headers.push_back(signedRequest.header);
    }
    std::atomic<int> distinctOk{0};
    std::vector<std::thread> distinctThreads;
    for (int i = 0; i < kThreadCount; ++i) {
        distinctThreads.emplace_back([&, i]() {
            const hawk::VerifyResult result =
                distinctVerifier->verify(headers[static_cast<std::size_t>(i)],
                                         makeGetContext(), 1700000050);
            if (result.ok) {
                distinctOk.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (std::thread& thread : distinctThreads) {
        thread.join();
    }
    EXPECT_EQ(distinctOk.load(), kThreadCount);
    EXPECT_EQ(distinctCache->size(), static_cast<std::size_t>(kThreadCount));
}

}  // namespace

int main() {
    struct TestCase {
        const char* name;
        void (*function)();
    };

    const TestCase tests[] = {
        {"crypto_primitives", test_crypto_primitives},
        {"content_type_main_type", test_content_type_main_type},
        {"parser_accepts_well_formed", test_parser_accepts_well_formed},
        {"parser_rejects_malformed", test_parser_rejects_malformed},
        {"verify_get_vector_and_tampering", test_verify_get_vector_and_tampering},
        {"verify_payload_signature", test_verify_payload_signature},
        {"newline_injection_blocked", test_newline_injection_blocked},
        {"replay_protection", test_replay_protection},
        {"timestamp_drift_correction", test_timestamp_drift_correction},
        {"signer_matches_reference_vectors", test_signer_matches_reference_vectors},
        {"concurrent_replay_and_distinct_requests",
         test_concurrent_replay_and_distinct_requests},
    };

    for (const TestCase& test : tests) {
        std::printf("[RUN ] %s\n", test.name);
        test.function();
    }

    std::printf("\n==== hawk_auth unit tests: %d checks, %d failures ====\n",
                g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
