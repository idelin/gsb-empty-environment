// hawk_auth.cpp — 纯 C++17 Hawk 服务端校验库实现 (无外部依赖)。

#include "hawk/hawk_auth.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <random>
#include <sstream>
#include <utility>

namespace hawk {

namespace {

// ---------------------------------------------------------------------------
// 字节 / 字符串辅助
// ---------------------------------------------------------------------------

bool isAsciiWhitespace(char c) {
    return c == ' ' || c == '\t';
}

bool isTokenChar(char c) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) != 0) {
        return true;
    }
    // RFC 7230 token 分隔符之外的 token 字符。
    switch (c) {
        case '!': case '#': case '$': case '%': case '&': case '\'':
        case '*': case '+': case '-': case '.': case '^': case '_':
        case '`': case '|': case '~':
            return true;
        default:
            return false;
    }
}

bool equalsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') {
            ca = static_cast<char>(ca + ('a' - 'A'));
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = static_cast<char>(cb + ('a' - 'A'));
        }
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

bool containsLineBreak(const std::string& value) {
    return value.find('\n') != std::string::npos ||
           value.find('\r') != std::string::npos;
}

bool parseDecimalEpochSeconds(const std::string& text, std::int64_t& value) {
    if (text.empty() || text.size() > 19) {
        return false;
    }
    std::int64_t result = 0;
    for (char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
        const int digit = c - '0';
        if (result > (INT64_MAX - digit) / 10) {
            return false;
        }
        result = result * 10 + digit;
    }
    value = result;
    return true;
}

std::string toDecimal(std::int64_t value) {
    return std::to_string(value);
}

// ---------------------------------------------------------------------------
// SHA-256 (FIPS 180-4)
// ---------------------------------------------------------------------------

class Sha256Hasher {
public:
    Sha256Hasher() {
        state_[0] = 0x6a09e667U;
        state_[1] = 0xbb67ae85U;
        state_[2] = 0x3c6ef372U;
        state_[3] = 0xa54ff53aU;
        state_[4] = 0x510e527fU;
        state_[5] = 0x9b05688cU;
        state_[6] = 0x1f83d9abU;
        state_[7] = 0x5be0cd19U;
    }

    void update(const std::uint8_t* data, std::size_t length) {
        bitLength_ += static_cast<std::uint64_t>(length) * 8U;
        for (std::size_t i = 0; i < length; ++i) {
            buffer_[bufferLength_++] = data[i];
            if (bufferLength_ == BLOCK_SIZE) {
                compress(buffer_);
                bufferLength_ = 0;
            }
        }
    }

    Sha256Digest finalize() {
        buffer_[bufferLength_++] = 0x80U;
        if (bufferLength_ > 56U) {
            while (bufferLength_ < BLOCK_SIZE) {
                buffer_[bufferLength_++] = 0U;
            }
            compress(buffer_);
            bufferLength_ = 0;
        }
        while (bufferLength_ < 56U) {
            buffer_[bufferLength_++] = 0U;
        }
        for (int i = 7; i >= 0; --i) {
            buffer_[bufferLength_++] =
                static_cast<std::uint8_t>((bitLength_ >> (8 * i)) & 0xFFU);
        }
        compress(buffer_);

        Sha256Digest digest{};
        for (std::size_t i = 0; i < 8; ++i) {
            digest[i * 4 + 0] = static_cast<std::uint8_t>((state_[i] >> 24) & 0xFFU);
            digest[i * 4 + 1] = static_cast<std::uint8_t>((state_[i] >> 16) & 0xFFU);
            digest[i * 4 + 2] = static_cast<std::uint8_t>((state_[i] >> 8) & 0xFFU);
            digest[i * 4 + 3] = static_cast<std::uint8_t>(state_[i] & 0xFFU);
        }
        return digest;
    }

private:
    static constexpr std::size_t BLOCK_SIZE = 64;

    static std::uint32_t rotr(std::uint32_t value, unsigned int bits) {
        return (value >> bits) | (value << (32 - bits));
    }

    void compress(const std::uint8_t block[BLOCK_SIZE]) {
        std::uint32_t words[64];
        for (std::size_t i = 0; i < 16; ++i) {
            words[i] = (static_cast<std::uint32_t>(block[i * 4 + 0]) << 24) |
                       (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                       (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                       static_cast<std::uint32_t>(block[i * 4 + 3]);
        }
        for (std::size_t i = 16; i < 64; ++i) {
            const std::uint32_t s0 =
                rotr(words[i - 15], 7) ^ rotr(words[i - 15], 18) ^
                (words[i - 15] >> 3);
            const std::uint32_t s1 =
                rotr(words[i - 2], 17) ^ rotr(words[i - 2], 19) ^
                (words[i - 2] >> 10);
            words[i] = words[i - 16] + s0 + words[i - 7] + s1;
        }

        static const std::uint32_t K[64] = {
            0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
            0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
            0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
            0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
            0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
            0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
            0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
            0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
            0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
            0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
            0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
            0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
            0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
            0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
            0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
            0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
        };

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];

        for (std::size_t i = 0; i < 64; ++i) {
            const std::uint32_t s1 =
                rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const std::uint32_t chosen = (e & f) ^ (~e & g);
            const std::uint32_t temp1 = h + s1 + chosen + K[i] + words[i];
            const std::uint32_t s0 =
                rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = s0 + majority;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::uint32_t state_[8];
    std::uint64_t bitLength_ = 0;
    std::uint8_t buffer_[BLOCK_SIZE]{};
    std::size_t bufferLength_ = 0;
};

}  // namespace

// ---------------------------------------------------------------------------
// 公开密码学接口
// ---------------------------------------------------------------------------

Sha256Digest sha256(const std::uint8_t* data, std::size_t length) {
    Sha256Hasher hasher;
    if (length != 0) {
        hasher.update(data, length);
    }
    return hasher.finalize();
}

Sha256Digest sha256(std::string_view data) {
    return sha256(static_cast<const std::uint8_t*>(
                      static_cast<const void*>(data.data())),
                  data.size());
}

Sha256Digest hmacSha256(const std::uint8_t* key, std::size_t keyLength,
                        const std::uint8_t* message, std::size_t messageLength) {
    constexpr std::size_t HMAC_BLOCK = 64;
    std::uint8_t paddedKey[HMAC_BLOCK]{};
    if (keyLength > HMAC_BLOCK) {
        const Sha256Digest keyDigest = sha256(key, keyLength);
        std::memcpy(paddedKey, keyDigest.data(), SHA256_DIGEST_BYTES);
    } else if (keyLength != 0) {
        std::memcpy(paddedKey, key, keyLength);
    }

    std::uint8_t innerPad[HMAC_BLOCK];
    std::uint8_t outerPad[HMAC_BLOCK];
    for (std::size_t i = 0; i < HMAC_BLOCK; ++i) {
        innerPad[i] = static_cast<std::uint8_t>(paddedKey[i] ^ 0x36U);
        outerPad[i] = static_cast<std::uint8_t>(paddedKey[i] ^ 0x5CU);
    }

    Sha256Hasher inner;
    inner.update(innerPad, HMAC_BLOCK);
    if (messageLength != 0) {
        inner.update(message, messageLength);
    }
    const Sha256Digest innerDigest = inner.finalize();

    Sha256Hasher outer;
    outer.update(outerPad, HMAC_BLOCK);
    outer.update(innerDigest.data(), SHA256_DIGEST_BYTES);
    return outer.finalize();
}

Sha256Digest hmacSha256(std::string_view key, std::string_view message) {
    return hmacSha256(
        static_cast<const std::uint8_t*>(static_cast<const void*>(key.data())),
        key.size(),
        static_cast<const std::uint8_t*>(
            static_cast<const void*>(message.data())),
        message.size());
}

namespace {

constexpr char BASE64_ALPHABET[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

}  // namespace

std::string base64Encode(const std::uint8_t* data, std::size_t length) {
    std::string encoded;
    encoded.resize(((length + 2U) / 3U) * 4U);
    std::size_t out = 0;
    for (std::size_t i = 0; i < length; i += 3) {
        const std::size_t remaining = length - i;
        std::uint32_t triple = static_cast<std::uint32_t>(data[i]) << 16;
        if (remaining >= 2) {
            triple |= static_cast<std::uint32_t>(data[i + 1]) << 8;
        }
        if (remaining >= 3) {
            triple |= static_cast<std::uint32_t>(data[i + 2]);
        }

        encoded[out++] = BASE64_ALPHABET[(triple >> 18) & 0x3FU];
        encoded[out++] = BASE64_ALPHABET[(triple >> 12) & 0x3FU];
        encoded[out++] = (remaining >= 2)
                             ? BASE64_ALPHABET[(triple >> 6) & 0x3FU]
                             : '=';
        encoded[out++] = (remaining >= 3) ? BASE64_ALPHABET[triple & 0x3FU]
                                          : '=';
    }
    return encoded;
}

std::string base64Encode(const Sha256Digest& digest) {
    return base64Encode(digest.data(), digest.size());
}

bool base64Decode(std::string_view encoded, std::vector<std::uint8_t>& output) {
    output.clear();
    if (encoded.empty()) {
        return true;
    }
    if (encoded.size() % 4U != 0U) {
        return false;
    }

    auto valueOf = [](char c) -> int {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc >= 'A' && uc <= 'Z') {
            return uc - 'A';
        }
        if (uc >= 'a' && uc <= 'z') {
            return uc - 'a' + 26;
        }
        if (uc >= '0' && uc <= '9') {
            return uc - '0' + 52;
        }
        if (c == '+') {
            return 62;
        }
        if (c == '/') {
            return 63;
        }
        return -1;
    };

    output.reserve(encoded.size() / 4U * 3U);
    bool seenPadding = false;
    for (std::size_t i = 0; i < encoded.size(); i += 4U) {
        const char c0 = encoded[i + 0];
        const char c1 = encoded[i + 1];
        const char c2 = encoded[i + 2];
        const char c3 = encoded[i + 3];

        const int v0 = valueOf(c0);
        const int v1 = valueOf(c1);
        if (v0 < 0 || v1 < 0) {
            return false;
        }

        const bool pad2 = (c2 == '=');
        const bool pad3 = (c3 == '=');
        if ((c2 != '=' && valueOf(c2) < 0) ||
            (c3 != '=' && valueOf(c3) < 0)) {
            return false;
        }

        if (pad2 || pad3) {
            // 填充只允许出现在最后一个四元组, 且形式必须是 "xx==" 或 "xxx="。
            if (i + 4U != encoded.size()) {
                return false;
            }
            seenPadding = true;
            if (pad2 && !pad3) {
                return false;  // "xx=x" 非法
            }
            const int v2 = pad2 ? 0 : valueOf(c2);
            if (pad2) {
                output.push_back(static_cast<std::uint8_t>((v0 << 2) | (v1 >> 4)));
            } else {
                const int v3 = valueOf(c3);
                output.push_back(static_cast<std::uint8_t>((v0 << 2) | (v1 >> 4)));
                output.push_back(static_cast<std::uint8_t>(
                    ((v1 & 0x0FU) << 4) | (v2 >> 2)));
                // pad3 为 true 时不写第三个字节; v3 在该分支未使用。
                (void)v3;
            }
        } else {
            const int v2 = valueOf(c2);
            const int v3 = valueOf(c3);
            output.push_back(static_cast<std::uint8_t>((v0 << 2) | (v1 >> 4)));
            output.push_back(static_cast<std::uint8_t>(
                ((v1 & 0x0FU) << 4) | (v2 >> 2)));
            output.push_back(static_cast<std::uint8_t>(
                ((v2 & 0x03U) << 6) | v3));
        }
    }
    (void)seenPadding;
    return true;
}

bool constantTimeEqual(const std::uint8_t* lhs, const std::uint8_t* rhs,
                       std::size_t length) {
    unsigned int difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference |= static_cast<unsigned int>(lhs[i]) ^
                      static_cast<unsigned int>(rhs[i]);
    }
    return difference == 0U;
}

const char* errorToString(HawkError error) {
    switch (error) {
        case HawkError::Ok: return "Ok";
        case HawkError::NoAuthorizationHeader: return "NoAuthorizationHeader";
        case HawkError::UnsupportedScheme: return "UnsupportedScheme";
        case HawkError::MalformedHeader: return "MalformedHeader";
        case HawkError::DuplicateAttribute: return "DuplicateAttribute";
        case HawkError::UnterminatedQuote: return "UnterminatedQuote";
        case HawkError::IllegalControlCharacter: return "IllegalControlCharacter";
        case HawkError::MissingAttribute: return "MissingAttribute";
        case HawkError::InvalidTimestamp: return "InvalidTimestamp";
        case HawkError::InvalidBase64: return "InvalidBase64";
        case HawkError::UnknownClient: return "UnknownClient";
        case HawkError::NewlineInjection: return "NewlineInjection";
        case HawkError::TimestampOutOfWindow: return "TimestampOutOfWindow";
        case HawkError::ReplayDetected: return "ReplayDetected";
        case HawkError::BadMac: return "BadMac";
        case HawkError::BadPayloadHash: return "BadPayloadHash";
    }
    return "UnknownError";
}

// ---------------------------------------------------------------------------
// 严格 Authorization 头解析
// ---------------------------------------------------------------------------

bool parseAuthorizationHeader(std::string_view headerValue, HeaderFields& out,
                              HawkError& error, std::string& detail) {
    out = HeaderFields{};
    error = HawkError::MalformedHeader;
    detail.clear();

    std::size_t pos = 0;
    const std::size_t size = headerValue.size();

    while (pos < size && isAsciiWhitespace(headerValue[pos])) {
        ++pos;
    }

    const std::size_t schemeStart = pos;
    while (pos < size && isTokenChar(headerValue[pos])) {
        ++pos;
    }
    const std::string_view scheme =
        headerValue.substr(schemeStart, pos - schemeStart);
    if (scheme.empty()) {
        detail = "missing authentication scheme";
        return false;
    }
    if (!equalsIgnoreCase(scheme, "hawk")) {
        error = HawkError::UnsupportedScheme;
        detail = "unsupported authentication scheme: ";
        detail.append(scheme.data(), scheme.size());
        return false;
    }

    if (pos >= size || !isAsciiWhitespace(headerValue[pos])) {
        detail = "expected whitespace after Hawk scheme";
        return false;
    }
    while (pos < size && isAsciiWhitespace(headerValue[pos])) {
        ++pos;
    }

    std::vector<std::string> seenNames;
    bool hasAttribute = false;
    bool expectAttribute = false;

    while (pos < size) {
        while (pos < size && isAsciiWhitespace(headerValue[pos])) {
            ++pos;
        }
        if (pos >= size) {
            if (expectAttribute) {
                detail = "trailing comma without attribute";
                return false;
            }
            break;
        }

        const std::size_t nameStart = pos;
        while (pos < size && isTokenChar(headerValue[pos])) {
            ++pos;
        }
        const std::string name(headerValue.substr(nameStart, pos - nameStart));
        if (name.empty()) {
            detail = "expected attribute name at position ";
            detail += std::to_string(pos);
            return false;
        }

        while (pos < size && isAsciiWhitespace(headerValue[pos])) {
            ++pos;
        }
        if (pos >= size || headerValue[pos] != '=') {
            detail = "expected '=' after attribute '" + name + "'";
            return false;
        }
        ++pos;
        while (pos < size && isAsciiWhitespace(headerValue[pos])) {
            ++pos;
        }
        if (pos >= size || headerValue[pos] != '"') {
            detail = "attribute '" + name + "' value must be a quoted string";
            return false;
        }
        ++pos;  // 跳过开引号

        std::string value;
        bool closed = false;
        while (pos < size) {
            const char c = headerValue[pos++];
            if (c == '"') {
                closed = true;
                break;
            }
            const unsigned char uc = static_cast<unsigned char>(c);
            if (uc < 0x20U || uc == 0x7FU) {
                error = HawkError::IllegalControlCharacter;
                detail = "control character in attribute '" + name + "'";
                return false;
            }
            value.push_back(c);
        }
        if (!closed) {
            error = HawkError::UnterminatedQuote;
            detail = "unterminated quoted value for attribute '" + name + "'";
            return false;
        }

        for (const std::string& seen : seenNames) {
            if (seen == name) {
                error = HawkError::DuplicateAttribute;
                detail = "duplicate attribute '" + name + "'";
                return false;
            }
        }
        seenNames.push_back(name);

        if (name == "id") {
            out.id = std::move(value);
        } else if (name == "ts") {
            out.ts = std::move(value);
        } else if (name == "nonce") {
            out.nonce = std::move(value);
        } else if (name == "hash") {
            out.hash = std::move(value);
        } else if (name == "ext") {
            out.ext = std::move(value);
        } else if (name == "mac") {
            out.mac = std::move(value);
        }
        // 未知属性按 Hawk 前向兼容策略保留解析但不参与规范化。

        hasAttribute = true;
        expectAttribute = false;

        while (pos < size && isAsciiWhitespace(headerValue[pos])) {
            ++pos;
        }
        if (pos < size) {
            if (headerValue[pos] != ',') {
                detail = "expected ',' after attribute '" + name + "'";
                return false;
            }
            ++pos;  // 消费逗号
            expectAttribute = true;
        }
    }

    if (expectAttribute) {
        detail = "trailing comma without attribute";
        return false;
    }

    if (!hasAttribute) {
        detail = "Hawk header contains no attributes";
        return false;
    }

    if (out.id.empty() || out.ts.empty() || out.nonce.empty() ||
        out.mac.empty()) {
        error = HawkError::MissingAttribute;
        detail = "required attributes id, ts, nonce and mac must be non-empty";
        return false;
    }
    error = HawkError::Ok;
    detail.clear();
    return true;
}

// ---------------------------------------------------------------------------
// Hawk 规范化串
// ---------------------------------------------------------------------------

std::string mainContentType(std::string_view contentType) {
    const std::size_t semicolon = contentType.find(';');
    std::string_view main = (semicolon == std::string_view::npos)
                                ? contentType
                                : contentType.substr(0, semicolon);

    std::size_t begin = 0;
    std::size_t end = main.size();
    while (begin < end && isAsciiWhitespace(main[begin])) {
        ++begin;
    }
    while (end > begin && isAsciiWhitespace(main[end - 1])) {
        --end;
    }

    std::string result;
    result.reserve(end - begin);
    for (std::size_t i = begin; i < end; ++i) {
        result.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(main[i]))));
    }
    return result;
}

std::string buildPayloadNormalized(const RequestContext& request) {
    std::string normalized;
    normalized.reserve(16 + request.contentType.size() + request.body.size());
    normalized += "hawk.1.payload\n";
    normalized += mainContentType(request.contentType);
    normalized.push_back('\n');
    normalized.append(request.body.data(), request.body.size());
    return normalized;
}

namespace {

bool appendCanonicalLine(std::string& normalized, const char* fieldName,
                         const std::string& value, HawkError& error,
                         std::string& detail) {
    if (containsLineBreak(value)) {
        error = HawkError::NewlineInjection;
        detail = std::string("line break (CR/LF) detected in canonical field '") +
                 fieldName + "'";
        return false;
    }
    normalized += value;
    normalized.push_back('\n');
    return true;
}

}  // namespace

bool buildHeaderNormalized(const HeaderFields& fields,
                           const RequestContext& request,
                           std::string& normalized, HawkError& error) {
    std::string detail;
    normalized.clear();
    normalized.reserve(128 + fields.id.size() + fields.ts.size() +
                       fields.nonce.size() + request.method.size() +
                       request.uri.size() + request.host.size() +
                       request.port.size() + fields.hash.size() +
                       fields.ext.size());
    normalized += "hawk.1.header\n";

    if (!appendCanonicalLine(normalized, "ts", fields.ts, error, detail) ||
        !appendCanonicalLine(normalized, "nonce", fields.nonce, error, detail) ||
        !appendCanonicalLine(normalized, "method", request.method, error, detail) ||
        !appendCanonicalLine(normalized, "uri", request.uri, error, detail) ||
        !appendCanonicalLine(normalized, "host", request.host, error, detail) ||
        !appendCanonicalLine(normalized, "port", request.port, error, detail) ||
        !appendCanonicalLine(normalized, "hash", fields.hash, error, detail) ||
        !appendCanonicalLine(normalized, "ext", fields.ext, error, detail)) {
        return false;
    }
    error = HawkError::Ok;
    return true;
}

std::string buildTimestampChallenge(std::int64_t serverTimestampSec,
                                   std::string_view key) {
    const std::string serverTs = toDecimal(serverTimestampSec);
    std::string message = "hawk.1.ts\n";
    message += serverTs;
    message.push_back('\n');
    const std::string tsm = base64Encode(hmacSha256(key, message));
    return "Hawk ts=\"" + serverTs + "\", tsm=\"" + tsm + "\"";
}

std::string formatAuthorizationHeader(const HeaderFields& fields) {
    std::string header;
    header.reserve(fields.id.size() + fields.ts.size() +
                   fields.nonce.size() + fields.mac.size() +
                   fields.hash.size() + fields.ext.size() + 48);
    header += "Hawk id=\"";
    header += fields.id;
    header += "\", ts=\"";
    header += fields.ts;
    header += "\", nonce=\"";
    header += fields.nonce;
    header += "\", mac=\"";
    header += fields.mac;
    header += '"';
    if (!fields.hash.empty()) {
        header += ", hash=\"";
        header += fields.hash;
        header += '"';
    }
    if (!fields.ext.empty()) {
        header += ", ext=\"";
        header += fields.ext;
        header += '"';
    }
    return header;
}

// ---------------------------------------------------------------------------
// ReplayCache
// ---------------------------------------------------------------------------

ReplayCache::ReplayCache(std::chrono::seconds ttl)
    : ttlSeconds_(static_cast<std::int64_t>(ttl.count())) {}

ReplayCache::ReplayCache(std::int64_t ttlSeconds) : ttlSeconds_(ttlSeconds) {}

std::string ReplayCache::makeKey(const std::string& id, const std::string& ts,
                                 const std::string& nonce) {
    std::string key;
    key.reserve(id.size() + ts.size() + nonce.size() + 2);
    key += id;
    key.push_back('\0');
    key += ts;
    key.push_back('\0');
    key += nonce;
    return key;
}

void ReplayCache::pruneLocked(std::int64_t nowEpochSec) {
    for (auto it = seen_.begin(); it != seen_.end();) {
        if (nowEpochSec >= it->second.expiresAt) {
            it = seen_.erase(it);
        } else {
            ++it;
        }
    }
}

bool ReplayCache::checkAndInsert(const std::string& id, const std::string& ts,
                                 const std::string& nonce,
                                 std::int64_t nowEpochSec) {
    const std::string key = makeKey(id, ts, nonce);
    std::lock_guard<std::mutex> lock(mutex_);

    const auto existing = seen_.find(key);
    if (existing != seen_.end()) {
        if (nowEpochSec < existing->second.expiresAt) {
            return false;  // 窗口内重放
        }
        seen_.erase(existing);
    }

    seen_.emplace(key, Entry{nowEpochSec + ttlSeconds_});
    if (seen_.size() > 100000U) {
        pruneLocked(nowEpochSec);
    }
    return true;
}

void ReplayCache::prune(std::int64_t nowEpochSec) {
    std::lock_guard<std::mutex> lock(mutex_);
    pruneLocked(nowEpochSec);
}

std::size_t ReplayCache::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return seen_.size();
}

void ReplayCache::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    seen_.clear();
}

// ---------------------------------------------------------------------------
// Verifier
// ---------------------------------------------------------------------------

Verifier::Verifier(CredentialResolver resolver, VerifierConfig config,
                   std::shared_ptr<ReplayCache> cache)
    : resolver_(std::move(resolver)),
      config_(config),
      cache_(cache ? std::move(cache)
                   : std::make_shared<ReplayCache>(config.replayTtlSec)) {
    if (config_.timestampSkewSec < 0) {
        config_.timestampSkewSec = 0;
    }
    if (config_.replayTtlSec <= 0) {
        config_.replayTtlSec = 300;
        cache_ = std::make_shared<ReplayCache>(config_.replayTtlSec);
    }
}

const VerifierConfig& Verifier::config() const {
    return config_;
}

std::shared_ptr<ReplayCache> Verifier::replayCache() const {
    return cache_;
}

std::int64_t currentEpochSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

VerifyResult Verifier::verify(std::string_view authorizationHeader,
                              const RequestContext& request) const {
    return verify(authorizationHeader, request, currentEpochSeconds());
}

VerifyResult Verifier::verify(std::string_view authorizationHeader,
                              const RequestContext& request,
                              std::int64_t nowEpochSec) const {
    VerifyResult result;

    if (authorizationHeader.empty()) {
        result.error = HawkError::NoAuthorizationHeader;
        result.detail = "Authorization header is empty";
        return result;
    }

    HeaderFields fields;
    HawkError parseError = HawkError::MalformedHeader;
    std::string parseDetail;
    if (!parseAuthorizationHeader(authorizationHeader, fields, parseError,
                                   parseDetail)) {
        result.error = parseError;
        result.detail = parseDetail;
        return result;
    }
    result.fields = fields;

    std::int64_t clientTs = 0;
    if (!parseDecimalEpochSeconds(fields.ts, clientTs)) {
        result.error = HawkError::InvalidTimestamp;
        result.detail = "ts must be a decimal Unix epoch second";
        return result;
    }

    if (!resolver_) {
        result.error = HawkError::UnknownClient;
        result.detail = "credential resolver is not configured";
        return result;
    }
    const std::optional<Credential> credential = resolver_(fields.id);
    if (!credential.has_value() || credential->key.empty()) {
        result.error = HawkError::UnknownClient;
        result.detail = "no credential registered for id '" + fields.id + "'";
        return result;
    }

    std::string normalized;
    HawkError canonicalError = HawkError::Ok;
    if (!buildHeaderNormalized(fields, request, normalized, canonicalError)) {
        result.error = canonicalError;
        result.detail = errorToString(canonicalError);
        return result;
    }

    const std::int64_t skew = config_.timestampSkewSec;
    const std::int64_t drift =
        (nowEpochSec >= clientTs) ? (nowEpochSec - clientTs)
                                  : (clientTs - nowEpochSec);
    if (drift > skew) {
        const std::string serverTs = toDecimal(nowEpochSec);
        std::string tsMessage = "hawk.1.ts\n";
        tsMessage += serverTs;
        tsMessage.push_back('\n');
        const std::string tsm =
            base64Encode(hmacSha256(credential->key, tsMessage));
        result.error = HawkError::TimestampOutOfWindow;
        result.detail = "client timestamp drift " + std::to_string(drift) +
                        "s exceeds skew " + std::to_string(skew) + "s";
        result.serverTimestamp = serverTs;
        result.timestampMac = tsm;
        result.wwwAuthenticate =
            "Hawk ts=\"" + serverTs + "\", tsm=\"" + tsm + "\"";
        return result;
    }

    const Sha256Digest expectedMac = hmacSha256(credential->key, normalized);
    std::vector<std::uint8_t> providedMac;
    if (!base64Decode(fields.mac, providedMac)) {
        result.error = HawkError::InvalidBase64;
        result.detail = "mac is not valid standard Base64";
        return result;
    }
    if (providedMac.size() != SHA256_DIGEST_BYTES ||
        !constantTimeEqual(providedMac.data(), expectedMac.data(),
                           SHA256_DIGEST_BYTES)) {
        result.error = HawkError::BadMac;
        result.detail = "Hawk MAC verification failed";
        return result;
    }

    if (!fields.hash.empty()) {
        const std::string payloadNormalized = buildPayloadNormalized(request);
        const Sha256Digest expectedHash = sha256(payloadNormalized);
        std::vector<std::uint8_t> providedHash;
        if (!base64Decode(fields.hash, providedHash)) {
            result.error = HawkError::InvalidBase64;
            result.detail = "hash is not valid standard Base64";
            return result;
        }
        if (providedHash.size() != SHA256_DIGEST_BYTES ||
            !constantTimeEqual(providedHash.data(), expectedHash.data(),
                                SHA256_DIGEST_BYTES)) {
            result.error = HawkError::BadPayloadHash;
            result.detail = "Hawk payload hash verification failed";
            return result;
        }
    }

    if (cache_ &&
        !cache_->checkAndInsert(fields.id, fields.ts, fields.nonce,
                                nowEpochSec)) {
        result.error = HawkError::ReplayDetected;
        result.detail = "replayed (id, ts, nonce) detected within replay window";
        return result;
    }

    result.ok = true;
    result.error = HawkError::Ok;
    result.detail.clear();
    return result;
}

// ---------------------------------------------------------------------------
// 客户端签名辅助
// ---------------------------------------------------------------------------

std::string generateNonce(std::size_t randomBytes) {
    static thread_local std::mt19937_64 rng(
        static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count()) ^
        static_cast<std::uint64_t>(std::random_device{}()));
    std::vector<std::uint8_t> bytes(randomBytes);
    for (std::size_t i = 0; i < randomBytes; ++i) {
        bytes[i] = static_cast<std::uint8_t>(rng() & 0xFFU);
    }
    return base64Encode(bytes.data(), bytes.size());
}

SignResult signRequest(const Credential& credential,
                       const RequestContext& request,
                       const SignOptions& options) {
    SignResult result;
    result.timestampSec =
        (options.timestampSec != 0) ? options.timestampSec
                                    : currentEpochSeconds();
    result.nonce = options.nonce.empty() ? generateNonce() : options.nonce;

    HeaderFields fields;
    fields.id = credential.id;
    fields.ts = toDecimal(result.timestampSec);
    fields.nonce = result.nonce;
    fields.ext = options.ext;

    if (options.computePayloadHash) {
        result.payloadNormalized = buildPayloadNormalized(request);
        result.hashBase64 = base64Encode(sha256(result.payloadNormalized));
        fields.hash = result.hashBase64;
    } else if (!options.hash.empty()) {
        result.hashBase64 = options.hash;
        fields.hash = options.hash;
        result.payloadNormalized = buildPayloadNormalized(request);
    }

    HawkError canonicalError = HawkError::Ok;
    std::string normalized;
    if (!buildHeaderNormalized(fields, request, normalized, canonicalError)) {
        result.error = canonicalError;
        result.detail = errorToString(canonicalError);
        return result;
    }
    result.normalized = normalized;
    result.macBase64 = base64Encode(hmacSha256(credential.key, normalized));
    fields.mac = result.macBase64;
    result.header = formatAuthorizationHeader(fields);
    result.ok = true;
    result.error = HawkError::Ok;
    return result;
}

}  // namespace hawk
