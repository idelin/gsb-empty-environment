#include "sip_digest/sip_digest.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace sip_digest {
namespace {

constexpr std::array<std::uint32_t, 64> kSha256RoundConstants = {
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
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

std::uint32_t rotate_right(std::uint32_t value, std::uint32_t amount) {
    return (value >> amount) | (value << (32U - amount));
}

std::uint32_t load_big_endian(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

void store_big_endian(std::uint8_t* data, std::uint32_t value) {
    data[0] = static_cast<std::uint8_t>(value >> 24U);
    data[1] = static_cast<std::uint8_t>(value >> 16U);
    data[2] = static_cast<std::uint8_t>(value >> 8U);
    data[3] = static_cast<std::uint8_t>(value);
}

class Sha256 {
public:
    Sha256()
        : state_{0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
                 0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U} {
        buffer_.fill(0U);
    }

    void update(const std::uint8_t* data, std::size_t length) {
        total_bytes_ += static_cast<std::uint64_t>(length);

        while (length > 0U) {
            const std::size_t available = buffer_.size() - buffer_size_;
            const std::size_t take = std::min(available, length);
            std::memcpy(buffer_.data() + buffer_size_, data, take);

            buffer_size_ += take;
            data += take;
            length -= take;

            if (buffer_size_ == buffer_.size()) {
                transform(buffer_.data());
                buffer_size_ = 0U;
            }
        }
    }

    void update(std::string_view input) {
        update(reinterpret_cast<const std::uint8_t*>(input.data()),
               input.size());
    }

    std::array<std::uint8_t, 32> finish() {
        const std::uint64_t bit_length = total_bytes_ * 8U;

        buffer_[buffer_size_++] = 0x80U;
        if (buffer_size_ > 56U) {
            while (buffer_size_ < buffer_.size()) {
                buffer_[buffer_size_++] = 0U;
            }
            transform(buffer_.data());
            buffer_size_ = 0U;
        }

        while (buffer_size_ < 56U) {
            buffer_[buffer_size_++] = 0U;
        }

        for (std::size_t index = 0U; index < 8U; ++index) {
            const std::uint32_t shift =
                static_cast<std::uint32_t>(56U - index * 8U);
            buffer_[56U + index] =
                static_cast<std::uint8_t>(bit_length >> shift);
        }
        buffer_size_ = 64U;

        transform(buffer_.data());

        std::array<std::uint8_t, 32> output{};
        for (std::size_t index = 0U; index < state_.size(); ++index) {
            store_big_endian(output.data() + index * 4U, state_[index]);
        }
        return output;
    }

private:
    void transform(const std::uint8_t* block) {
        std::array<std::uint32_t, 64> words{};
        for (std::size_t index = 0U; index < 16U; ++index) {
            words[index] = load_big_endian(block + index * 4U);
        }

        for (std::size_t index = 16U; index < words.size(); ++index) {
            const std::uint32_t s0 =
                rotate_right(words[index - 15U], 7U) ^
                rotate_right(words[index - 15U], 18U) ^
                (words[index - 15U] >> 3U);
            const std::uint32_t s1 =
                rotate_right(words[index - 2U], 17U) ^
                rotate_right(words[index - 2U], 19U) ^
                (words[index - 2U] >> 10U);
            words[index] = words[index - 16U] + s0 +
                           words[index - 7U] + s1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];

        for (std::size_t index = 0U; index < words.size(); ++index) {
            const std::uint32_t sum1 =
                rotate_right(e, 6U) ^ rotate_right(e, 11U) ^
                rotate_right(e, 25U);
            const std::uint32_t choice = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 =
                h + sum1 + choice + kSha256RoundConstants[index] +
                words[index];
            const std::uint32_t sum0 =
                rotate_right(a, 2U) ^ rotate_right(a, 13U) ^
                rotate_right(a, 22U);
            const std::uint32_t majority =
                (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = sum0 + majority;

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

    std::array<std::uint32_t, 8> state_;
    std::array<std::uint8_t, 64> buffer_;
    std::size_t buffer_size_ = 0U;
    std::uint64_t total_bytes_ = 0U;
};

char lower_ascii(char value) {
    if (value >= 'A' && value <= 'Z') {
        return static_cast<char>(value - 'A' + 'a');
    }
    return value;
}

std::string to_lower_ascii(std::string_view input) {
    std::string output;
    output.reserve(input.size());
    for (const char value : input) {
        output.push_back(lower_ascii(value));
    }
    return output;
}

bool is_hex_digit(char value) {
    return (value >= '0' && value <= '9') ||
           (value >= 'a' && value <= 'f') ||
           (value >= 'A' && value <= 'F');
}

bool is_hex_string(std::string_view value, std::size_t expected_size) {
    if (value.size() != expected_size) {
        return false;
    }
    for (const char digit : value) {
        if (!is_hex_digit(digit)) {
            return false;
        }
    }
    return true;
}

std::uint8_t hex_value(char digit) {
    if (digit >= '0' && digit <= '9') {
        return static_cast<std::uint8_t>(digit - '0');
    }
    if (digit >= 'a' && digit <= 'f') {
        return static_cast<std::uint8_t>(digit - 'a' + 10);
    }
    return static_cast<std::uint8_t>(digit - 'A' + 10);
}

bool parse_nonce_count(std::string_view value, std::uint32_t& parsed) {
    if (!is_hex_string(value, 8U)) {
        return false;
    }

    std::uint32_t result = 0U;
    for (const char digit : value) {
        result = (result << 4U) | hex_value(digit);
    }
    if (result == 0U) {
        return false;
    }
    parsed = result;
    return true;
}

bool constant_time_equal(std::string_view left, std::string_view right) {
    const std::size_t maximum = std::max(left.size(), right.size());
    volatile std::uint8_t difference =
        left.size() == right.size() ? static_cast<std::uint8_t>(0U)
                                    : static_cast<std::uint8_t>(1U);

    for (std::size_t index = 0U; index < maximum; ++index) {
        const std::uint8_t left_byte =
            index < left.size()
                ? static_cast<std::uint8_t>(left[index])
                : static_cast<std::uint8_t>(0U);
        const std::uint8_t right_byte =
            index < right.size()
                ? static_cast<std::uint8_t>(right[index])
                : static_cast<std::uint8_t>(0U);
        difference = static_cast<std::uint8_t>(
            difference | static_cast<std::uint8_t>(left_byte ^ right_byte));
    }

    return difference == 0U;
}

bool is_ows(char value) {
    return value == ' ' || value == '\t';
}

std::string_view trim_ows(std::string_view value) {
    std::size_t begin = 0U;
    std::size_t end = value.size();
    while (begin < end && is_ows(value[begin])) {
        ++begin;
    }
    while (end > begin && is_ows(value[end - 1U])) {
        --end;
    }
    return value.substr(begin, end - begin);
}

bool is_token_character(char value) {
    const unsigned char unsigned_value =
        static_cast<unsigned char>(value);
    if ((unsigned_value >= static_cast<unsigned char>('a') &&
         unsigned_value <= static_cast<unsigned char>('z')) ||
        (unsigned_value >= static_cast<unsigned char>('A') &&
         unsigned_value <= static_cast<unsigned char>('Z')) ||
        (unsigned_value >= static_cast<unsigned char>('0') &&
         unsigned_value <= static_cast<unsigned char>('9'))) {
        return true;
    }

    switch (value) {
        case '!':
        case '#':
        case '$':
        case '%':
        case '&':
        case '\'':
        case '*':
        case '+':
        case '-':
        case '.':
        case '^':
        case '_':
        case '`':
        case '|':
        case '~':
            return true;
        default:
            return false;
    }
}

enum class ParseStatus {
    Ok,
    UnsupportedScheme,
    Malformed,
};

ParseStatus parse_digest_authorization(
    std::string_view input, std::map<std::string, std::string>& parameters) {
    for (const char character : input) {
        const unsigned char unsigned_value =
            static_cast<unsigned char>(character);
        if (character == '\r' || character == '\n' ||
            (unsigned_value < 0x20U &&
             character != ' ' && character != '\t')) {
            return ParseStatus::Malformed;
        }
    }

    std::size_t position = 0U;
    while (position < input.size() && is_ows(input[position])) {
        ++position;
    }

    const std::size_t scheme_begin = position;
    while (position < input.size() && is_token_character(input[position])) {
        ++position;
    }
    if (scheme_begin == position) {
        return ParseStatus::Malformed;
    }

    const std::string scheme =
        to_lower_ascii(input.substr(scheme_begin, position - scheme_begin));
    if (scheme != "digest") {
        return ParseStatus::UnsupportedScheme;
    }
    if (position >= input.size() || !is_ows(input[position])) {
        return ParseStatus::Malformed;
    }
    while (position < input.size() && is_ows(input[position])) {
        ++position;
    }
    if (position >= input.size()) {
        return ParseStatus::Malformed;
    }

    while (position < input.size()) {
        while (position < input.size() &&
               (is_ows(input[position]) || input[position] == ',')) {
            ++position;
        }
        if (position >= input.size()) {
            break;
        }

        const std::size_t name_begin = position;
        while (position < input.size() &&
               is_token_character(input[position])) {
            ++position;
        }
        if (name_begin == position) {
            return ParseStatus::Malformed;
        }
        std::string name =
            to_lower_ascii(input.substr(name_begin, position - name_begin));
        if (parameters.find(name) != parameters.end()) {
            return ParseStatus::Malformed;
        }

        while (position < input.size() && is_ows(input[position])) {
            ++position;
        }
        if (position >= input.size() || input[position] != '=') {
            return ParseStatus::Malformed;
        }
        ++position;
        while (position < input.size() && is_ows(input[position])) {
            ++position;
        }
        if (position >= input.size()) {
            return ParseStatus::Malformed;
        }

        std::string value;
        if (input[position] == '"') {
            ++position;
            bool closed = false;
            while (position < input.size()) {
                const char character = input[position++];
                if (character == '"') {
                    closed = true;
                    break;
                }
                if (character == '\\') {
                    if (position >= input.size()) {
                        return ParseStatus::Malformed;
                    }
                    value.push_back(input[position++]);
                } else {
                    value.push_back(character);
                }
            }
            if (!closed) {
                return ParseStatus::Malformed;
            }
        } else {
            const std::size_t value_begin = position;
            while (position < input.size() && input[position] != ',' &&
                   !is_ows(input[position])) {
                if (input[position] == '"' || input[position] == '\\') {
                    return ParseStatus::Malformed;
                }
                ++position;
            }
            if (value_begin == position) {
                return ParseStatus::Malformed;
            }
            value.assign(input.substr(value_begin, position - value_begin));
        }

        while (position < input.size() && is_ows(input[position])) {
            ++position;
        }
        if (position < input.size() && input[position] != ',') {
            return ParseStatus::Malformed;
        }
        parameters.emplace(std::move(name), std::move(value));
    }

    if (parameters.empty()) {
        return ParseStatus::Malformed;
    }
    return ParseStatus::Ok;
}

bool is_unreserved(unsigned char value) {
    return (value >= static_cast<unsigned char>('a') &&
            value <= static_cast<unsigned char>('z')) ||
           (value >= static_cast<unsigned char>('A') &&
            value <= static_cast<unsigned char>('Z')) ||
           (value >= static_cast<unsigned char>('0') &&
            value <= static_cast<unsigned char>('9')) ||
           value == static_cast<unsigned char>('-') ||
           value == static_cast<unsigned char>('.') ||
           value == static_cast<unsigned char>('_') ||
           value == static_cast<unsigned char>('~');
}

std::string normalize_percent_encoding(std::string_view input) {
    std::string output;
    output.reserve(input.size());
    const char hex_digits[] = "0123456789ABCDEF";

    for (std::size_t index = 0U; index < input.size(); ++index) {
        if (input[index] == '%' && index + 2U < input.size() &&
            is_hex_digit(input[index + 1U]) &&
            is_hex_digit(input[index + 2U])) {
            const std::uint8_t decoded = static_cast<std::uint8_t>(
                (hex_value(input[index + 1U]) << 4U) |
                hex_value(input[index + 2U]));
            if (is_unreserved(decoded)) {
                output.push_back(static_cast<char>(decoded));
            } else {
                output.push_back('%');
                output.push_back(hex_digits[decoded >> 4U]);
                output.push_back(hex_digits[decoded & 0x0fU]);
            }
            index += 2U;
        } else {
            output.push_back(input[index]);
        }
    }
    return output;
}

bool parse_port(std::string_view text, std::uint32_t& port) {
    if (text.empty()) {
        return false;
    }

    std::uint32_t result = 0U;
    for (const char digit : text) {
        if (digit < '0' || digit > '9') {
            return false;
        }
        result = result * 10U +
                 static_cast<std::uint32_t>(digit - '0');
        if (result > 65535U) {
            return false;
        }
    }
    if (result == 0U) {
        return false;
    }
    port = result;
    return true;
}

bool contains_unsafe_header_character(std::string_view value) {
    for (const char character : value) {
        const unsigned char unsigned_value =
            static_cast<unsigned char>(character);
        if (character == '\r' || character == '\n' ||
            unsigned_value < 0x20U || unsigned_value == 0x7fU) {
            return true;
        }
    }
    return false;
}

bool append_quoted_header_value(std::string& output,
                                std::string_view value) {
    if (contains_unsafe_header_character(value)) {
        return false;
    }

    output.push_back('"');
    for (const char character : value) {
        if (character == '"' || character == '\\') {
            output.push_back('\\');
        }
        output.push_back(character);
    }
    output.push_back('"');
    return true;
}

std::string random_token() {
    std::random_device random_device;
    std::uint8_t bytes[16]{};
    for (std::size_t index = 0U; index < sizeof(bytes); ++index) {
        bytes[index] =
            static_cast<std::uint8_t>(random_device() & 0xffU);
    }

    const char hex_digits[] = "0123456789abcdef";
    std::string token;
    token.reserve(sizeof(bytes) * 2U);
    for (const std::uint8_t byte : bytes) {
        token.push_back(hex_digits[byte >> 4U]);
        token.push_back(hex_digits[byte & 0x0fU]);
    }
    return token;
}

}  // namespace

std::string sha256_hex(std::string_view input) {
    Sha256 hash;
    hash.update(input);
    const std::array<std::uint8_t, 32> digest = hash.finish();

    const char hex_digits[] = "0123456789abcdef";
    std::string output;
    output.reserve(digest.size() * 2U);
    for (const std::uint8_t byte : digest) {
        output.push_back(hex_digits[byte >> 4U]);
        output.push_back(hex_digits[byte & 0x0fU]);
    }
    return output;
}

std::string algorithm_name(DigestAlgorithm algorithm) {
    switch (algorithm) {
        case DigestAlgorithm::Sha256:
            return "SHA-256";
        case DigestAlgorithm::Sha256Sess:
            return "SHA-256-sess";
    }
    return {};
}

std::string qop_name(DigestQop qop) {
    switch (qop) {
        case DigestQop::Auth:
            return "auth";
        case DigestQop::AuthInt:
            return "auth-int";
    }
    return {};
}

std::string digest_response(
    std::string_view username, std::string_view realm,
    std::string_view password, DigestAlgorithm algorithm,
    std::string_view nonce, std::string_view nc, std::string_view cnonce,
    std::optional<DigestQop> qop, std::string_view method,
    std::string_view uri, std::string_view entity_body) {
    std::string a1_input;
    a1_input.reserve(username.size() + realm.size() + password.size() + 2U);
    a1_input.append(username);
    a1_input.push_back(':');
    a1_input.append(realm);
    a1_input.push_back(':');
    a1_input.append(password);

    std::string ha1 = sha256_hex(a1_input);
    if (algorithm == DigestAlgorithm::Sha256Sess) {
        std::string session_input = ha1;
        session_input.push_back(':');
        session_input.append(nonce);
        session_input.push_back(':');
        session_input.append(cnonce);
        ha1 = sha256_hex(session_input);
    }

    std::string a2_input;
    a2_input.reserve(method.size() + uri.size() + 66U);
    a2_input.append(method);
    a2_input.push_back(':');
    a2_input.append(uri);
    if (qop.has_value() && *qop == DigestQop::AuthInt) {
        a2_input.push_back(':');
        a2_input.append(sha256_hex(entity_body));
    }
    const std::string ha2 = sha256_hex(a2_input);

    std::string response_input = ha1;
    response_input.push_back(':');
    response_input.append(nonce);
    response_input.push_back(':');
    if (qop.has_value()) {
        response_input.append(nc);
        response_input.push_back(':');
        response_input.append(cnonce);
        response_input.push_back(':');
        response_input.append(qop_name(*qop));
        response_input.push_back(':');
    }
    response_input.append(ha2);
    return sha256_hex(response_input);
}

std::string normalize_sip_uri(std::string_view uri) {
    uri = trim_ows(uri);
    if (uri.empty()) {
        return {};
    }
    for (const char character : uri) {
        const unsigned char unsigned_value =
            static_cast<unsigned char>(character);
        if (unsigned_value <= 0x20U || unsigned_value == 0x7fU) {
            return {};
        }
    }
    if (uri == "*") {
        return "*";
    }

    const std::size_t colon = uri.find(':');
    if (colon == std::string_view::npos || colon == 0U) {
        return {};
    }
    const std::string scheme = to_lower_ascii(uri.substr(0U, colon));
    for (const char character : scheme) {
        if (!((character >= 'a' && character <= 'z') ||
              (character >= '0' && character <= '9') ||
              character == '-' || character == '+' || character == '.')) {
            return {};
        }
    }

    const std::string_view remainder = uri.substr(colon + 1U);
    if (remainder.empty()) {
        return {};
    }
    if (scheme != "sip" && scheme != "sips") {
        return scheme + ":" + normalize_percent_encoding(remainder);
    }

    std::string_view headers;
    std::string_view authority_and_parameters = remainder;
    if (const std::size_t question = remainder.find('?');
        question != std::string_view::npos) {
        authority_and_parameters = remainder.substr(0U, question);
        headers = remainder.substr(question);
    }

    std::string_view parameters;
    if (const std::size_t semicolon = authority_and_parameters.find(';');
        semicolon != std::string_view::npos) {
        parameters = authority_and_parameters.substr(semicolon);
        authority_and_parameters =
            authority_and_parameters.substr(0U, semicolon);
    }

    std::string_view userinfo;
    std::string_view host_port = authority_and_parameters;
    if (const std::size_t at = authority_and_parameters.rfind('@');
        at != std::string_view::npos) {
        userinfo = authority_and_parameters.substr(0U, at);
        host_port = authority_and_parameters.substr(at + 1U);
        if (userinfo.empty()) {
            return {};
        }
    }

    std::string normalized_host;
    std::optional<std::uint32_t> port;
    if (!host_port.empty() && host_port.front() == '[') {
        const std::size_t closing = host_port.find(']');
        if (closing == std::string_view::npos) {
            return {};
        }
        normalized_host =
            to_lower_ascii(host_port.substr(0U, closing + 1U));
        const std::string_view suffix = host_port.substr(closing + 1U);
        if (!suffix.empty()) {
            if (suffix.front() != ':') {
                return {};
            }
            std::uint32_t parsed_port = 0U;
            if (!parse_port(suffix.substr(1U), parsed_port)) {
                return {};
            }
            port = parsed_port;
        }
    } else {
        if (host_port.empty()) {
            return {};
        }
        const std::size_t port_colon = host_port.rfind(':');
        if (port_colon != std::string_view::npos) {
            std::uint32_t parsed_port = 0U;
            if (!parse_port(host_port.substr(port_colon + 1U),
                            parsed_port)) {
                return {};
            }
            port = parsed_port;
            host_port = host_port.substr(0U, port_colon);
        }
        if (host_port.empty()) {
            return {};
        }
        normalized_host = to_lower_ascii(host_port);
    }

    const std::uint32_t default_port =
        scheme == "sips" ? 5061U : 5060U;
    if (port.has_value() && *port == default_port) {
        port.reset();
    }

    std::string output = scheme;
    output.push_back(':');
    if (!userinfo.empty()) {
        output.append(normalize_percent_encoding(userinfo));
        output.push_back('@');
    }
    output.append(normalized_host);
    if (port.has_value()) {
        output.push_back(':');
        output.append(std::to_string(*port));
    }
    output.append(normalize_percent_encoding(parameters));
    output.append(normalize_percent_encoding(headers));
    return output;
}

bool InMemoryUserStore::add_user(std::string username, std::string password,
                                 bool locked) {
    if (username.empty()) {
        return false;
    }
    const auto existing = users_.find(username);
    if (existing != users_.end()) {
        return false;
    }

    UserRecord record;
    record.username = std::move(username);
    record.password = std::move(password);
    record.locked = locked;
    const std::string key = record.username;
    users_.emplace(key, std::move(record));
    return true;
}

std::optional<UserRecord> InMemoryUserStore::find_exact(
    std::string_view username) const {
    const auto found = users_.find(std::string(username));
    if (found == users_.end()) {
        return std::nullopt;
    }
    return found->second;
}

std::optional<UserRecord> InMemoryUserStore::find_by_userhash(
    std::string_view userhash, std::string_view realm) const {
    const std::string normalized_hash = to_lower_ascii(userhash);
    for (const auto& entry : users_) {
        const std::string expected = sha256_hex(
            entry.second.username + ":" + std::string(realm));
        if (constant_time_equal(normalized_hash, expected)) {
            return entry.second;
        }
    }
    return std::nullopt;
}

struct DigestAuthEngine::Impl {
    struct NonceRecord {
        std::string realm;
        std::string opaque;
        std::chrono::steady_clock::time_point issued_at;
        std::chrono::steady_clock::time_point expires_at;
        std::size_t max_uses = 0U;
        std::size_t uses = 0U;
        std::uint32_t last_nc = 0U;
    };

    Impl(std::string configured_realm, const UserStore& configured_users,
         DigestPolicy configured_policy, SteadyClock configured_clock,
         TokenGenerator configured_generator)
        : realm(std::move(configured_realm)),
          users(configured_users),
          policy(std::move(configured_policy)),
          clock(std::move(configured_clock)),
          token_generator(std::move(configured_generator)) {}

    std::string make_token() const {
        for (std::size_t attempt = 0U; attempt < 32U; ++attempt) {
            std::string candidate =
                token_generator ? token_generator() : random_token();
            if (candidate.empty() ||
                contains_unsafe_header_character(candidate)) {
                continue;
            }
            if (nonces.find(candidate) == nonces.end()) {
                return candidate;
            }
        }
        throw std::runtime_error("unable to generate a unique nonce");
    }

    void prune(std::chrono::steady_clock::time_point now) const {
        for (auto iterator = nonces.begin(); iterator != nonces.end();) {
            if (now >= iterator->second.expires_at + policy.stale_grace) {
                iterator = nonces.erase(iterator);
            } else {
                ++iterator;
            }
        }

        while (nonces.size() >= policy.max_nonce_records &&
               !nonces.empty()) {
            auto oldest = nonces.begin();
            for (auto iterator = nonces.begin(); iterator != nonces.end();
                 ++iterator) {
                if (iterator->second.expires_at <
                    oldest->second.expires_at) {
                    oldest = iterator;
                }
            }
            nonces.erase(oldest);
        }
    }

    std::string realm;
    const UserStore& users;
    DigestPolicy policy;
    SteadyClock clock;
    TokenGenerator token_generator;
    mutable std::mutex mutex;
    mutable std::map<std::string, NonceRecord> nonces;
};

namespace {

AuthResult authentication_failure(AuthError error) {
    AuthResult result;
    result.error = error;
    return result;
}

}  // namespace

DigestAuthEngine::DigestAuthEngine(std::string realm, const UserStore& users,
                                   DigestPolicy policy, SteadyClock clock,
                                   TokenGenerator token_generator)
    : impl_(new Impl(std::move(realm), users, std::move(policy),
                     std::move(clock), std::move(token_generator))) {
    if (impl_->realm.empty() ||
        contains_unsafe_header_character(impl_->realm)) {
        throw std::invalid_argument("realm must be non-empty and header-safe");
    }
    if (impl_->policy.nonce_lifetime <= std::chrono::seconds::zero()) {
        throw std::invalid_argument("nonce_lifetime must be positive");
    }
    if (impl_->policy.stale_grace < std::chrono::seconds::zero()) {
        throw std::invalid_argument("stale_grace must not be negative");
    }
    if (impl_->policy.nonce_max_uses == 0U ||
        impl_->policy.max_nonce_records == 0U) {
        throw std::invalid_argument(
            "nonce usage and record limits must be positive");
    }
    if (impl_->policy.challenge_algorithm == DigestAlgorithm::Sha256Sess &&
        !impl_->policy.allow_sha256_sess) {
        throw std::invalid_argument(
            "challenge algorithm is disabled by policy");
    }
    if (impl_->policy.require_auth_int &&
        !impl_->policy.allow_auth_int) {
        throw std::invalid_argument(
            "auth-int cannot be both required and disabled");
    }
    if (!impl_->clock) {
        impl_->clock = []() { return std::chrono::steady_clock::now(); };
    }
}

DigestAuthEngine::~DigestAuthEngine() = default;
DigestAuthEngine::DigestAuthEngine(DigestAuthEngine&&) noexcept = default;
DigestAuthEngine& DigestAuthEngine::operator=(DigestAuthEngine&&) noexcept =
    default;

AuthChallenge DigestAuthEngine::create_challenge(ChallengeHeader header,
                                                 bool stale) const {
    AuthChallenge challenge;
    challenge.header = header;
    challenge.header_name =
        header == ChallengeHeader::WwwAuthenticate
            ? "WWW-Authenticate"
            : "Proxy-Authenticate";
    challenge.realm = impl_->realm;
    challenge.algorithm = impl_->policy.challenge_algorithm;
    challenge.stale = stale;
    if (impl_->policy.require_auth_int) {
        challenge.qop = qop_name(DigestQop::AuthInt);
    } else if (impl_->policy.allow_auth_int) {
        challenge.qop = "auth,auth-int";
    } else {
        challenge.qop = qop_name(DigestQop::Auth);
    }

    const auto now = impl_->clock();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->prune(now);

    challenge.nonce = impl_->make_token();
    challenge.opaque.clear();
    for (std::size_t attempt = 0U; attempt < 32U; ++attempt) {
        std::string candidate = impl_->token_generator
                                    ? impl_->token_generator()
                                    : random_token();
        if (candidate.empty() ||
            contains_unsafe_header_character(candidate) ||
            candidate == challenge.nonce ||
            impl_->nonces.find(candidate) != impl_->nonces.end()) {
            continue;
        }
        challenge.opaque = std::move(candidate);
        break;
    }
    if (challenge.opaque.empty()) {
        throw std::runtime_error("unable to generate a unique opaque value");
    }

    Impl::NonceRecord record;
    record.realm = impl_->realm;
    record.opaque = challenge.opaque;
    record.issued_at = now;
    record.expires_at = record.issued_at + impl_->policy.nonce_lifetime;
    record.max_uses = impl_->policy.nonce_max_uses;
    impl_->nonces.emplace(challenge.nonce, std::move(record));

    std::string value = "Digest realm=";
    if (!append_quoted_header_value(value, challenge.realm)) {
        throw std::invalid_argument("realm cannot be emitted in a header");
    }
    value.append(", nonce=");
    if (!append_quoted_header_value(value, challenge.nonce)) {
        throw std::invalid_argument("nonce cannot be emitted in a header");
    }
    value.append(", algorithm=");
    value.append(algorithm_name(challenge.algorithm));
    value.append(", qop=");
    if (!append_quoted_header_value(value, challenge.qop)) {
        throw std::invalid_argument("qop cannot be emitted in a header");
    }
    value.append(", opaque=");
    if (!append_quoted_header_value(value, challenge.opaque)) {
        throw std::invalid_argument("opaque cannot be emitted in a header");
    }
    if (impl_->policy.allow_userhash) {
        value.append(", userhash=true");
    }
    if (challenge.stale) {
        value.append(", stale=TRUE");
    }
    challenge.header_value = std::move(value);
    return challenge;
}

AuthResult DigestAuthEngine::authenticate(
    const RequestContext& request, std::string_view authorization) const {
    const std::string_view trimmed = trim_ows(authorization);
    if (trimmed.empty()) {
        return authentication_failure(AuthError::MissingCredentials);
    }

    std::map<std::string, std::string> parameters;
    switch (parse_digest_authorization(trimmed, parameters)) {
        case ParseStatus::UnsupportedScheme:
            return authentication_failure(AuthError::UnsupportedScheme);
        case ParseStatus::Malformed:
            return authentication_failure(AuthError::MalformedCredentials);
        case ParseStatus::Ok:
            break;
    }

    const auto parameter = [&parameters](const char* name)
        -> const std::string* {
        const auto found = parameters.find(name);
        return found == parameters.end() ? nullptr : &found->second;
    };

    const std::string* username = parameter("username");
    const std::string* realm = parameter("realm");
    const std::string* nonce = parameter("nonce");
    const std::string* uri = parameter("uri");
    const std::string* response = parameter("response");
    const std::string* opaque = parameter("opaque");
    if (username == nullptr || realm == nullptr || nonce == nullptr ||
        uri == nullptr || response == nullptr || opaque == nullptr) {
        return authentication_failure(AuthError::MissingDirective);
    }
    if (username->empty() || uri->empty() || nonce->empty() ||
        opaque->empty()) {
        return authentication_failure(AuthError::MissingDirective);
    }
    if (!constant_time_equal(*realm, impl_->realm)) {
        return authentication_failure(AuthError::RealmMismatch);
    }
    if (request.method.empty() || request.request_uri.empty()) {
        return authentication_failure(AuthError::MalformedCredentials);
    }
    const std::string normalized_credential_uri = normalize_sip_uri(*uri);
    const std::string normalized_request_uri =
        normalize_sip_uri(request.request_uri);
    if (normalized_credential_uri.empty() ||
        normalized_request_uri.empty() ||
        !constant_time_equal(normalized_credential_uri,
                             normalized_request_uri)) {
        return authentication_failure(AuthError::UriMismatch);
    }

    const std::string* algorithm_text = parameter("algorithm");
    if (algorithm_text == nullptr) {
        return authentication_failure(AuthError::AlgorithmDowngrade);
    }
    const std::string algorithm = to_lower_ascii(*algorithm_text);
    DigestAlgorithm selected_algorithm;
    if (algorithm == "md5" || algorithm == "md5-sess") {
        return authentication_failure(AuthError::AlgorithmDowngrade);
    }
    if (algorithm == "sha-256") {
        selected_algorithm = DigestAlgorithm::Sha256;
    } else if (algorithm == "sha-256-sess") {
        if (!impl_->policy.allow_sha256_sess) {
            return authentication_failure(AuthError::UnsupportedAlgorithm);
        }
        selected_algorithm = DigestAlgorithm::Sha256Sess;
    } else {
        return authentication_failure(AuthError::UnsupportedAlgorithm);
    }

    const std::string* qop_text = parameter("qop");
    std::optional<DigestQop> selected_qop;
    if (qop_text == nullptr) {
        if (impl_->policy.require_qop) {
            return authentication_failure(AuthError::QopRequired);
        }
    } else {
        const std::string qop = to_lower_ascii(*qop_text);
        if (qop == "auth") {
            if (impl_->policy.require_auth_int) {
                return authentication_failure(AuthError::QopDowngrade);
            }
            selected_qop = DigestQop::Auth;
        } else if (qop == "auth-int") {
            if (!impl_->policy.allow_auth_int) {
                return authentication_failure(AuthError::UnsupportedQop);
            }
            selected_qop = DigestQop::AuthInt;
        } else {
            return authentication_failure(AuthError::UnsupportedQop);
        }
    }

    const std::string* cnonce = parameter("cnonce");
    if ((selected_qop.has_value() ||
         selected_algorithm == DigestAlgorithm::Sha256Sess) &&
        (cnonce == nullptr || cnonce->empty())) {
        return authentication_failure(AuthError::MissingDirective);
    }

    std::uint32_t nonce_count = 0U;
    if (selected_qop.has_value()) {
        const std::string* nc = parameter("nc");
        if (nc == nullptr || !parse_nonce_count(*nc, nonce_count)) {
            return authentication_failure(AuthError::InvalidNonceCount);
        }
    }

    if (!is_hex_string(*response, 64U)) {
        return authentication_failure(AuthError::InvalidResponseFormat);
    }

    bool userhash = false;
    if (const std::string* userhash_text = parameter("userhash");
        userhash_text != nullptr) {
        const std::string value = to_lower_ascii(*userhash_text);
        if (value == "true") {
            userhash = true;
        } else if (value != "false") {
            return authentication_failure(
                AuthError::MalformedCredentials);
        }
    }
    if (userhash && !impl_->policy.allow_userhash) {
        return authentication_failure(AuthError::UserhashNotAllowed);
    }

    std::optional<UserRecord> user;
    if (userhash) {
        user = impl_->users.find_by_userhash(*username, impl_->realm);
        if (!user.has_value()) {
            return authentication_failure(AuthError::UnknownUser);
        }
        const std::string expected_userhash =
            sha256_hex(user->username + ":" + impl_->realm);
        if (!constant_time_equal(to_lower_ascii(*username),
                                 expected_userhash)) {
            return authentication_failure(AuthError::UserhashMismatch);
        }
    } else {
        user = impl_->users.find_exact(*username);
        if (!user.has_value()) {
            return authentication_failure(AuthError::UnknownUser);
        }
    }
    if (user->locked) {
        return authentication_failure(AuthError::UserLocked);
    }

    const std::string expected_response = digest_response(
        *username, impl_->realm, user->password, selected_algorithm, *nonce,
        parameter("nc") != nullptr ? *parameter("nc") : std::string_view{},
        cnonce != nullptr ? std::string_view(*cnonce) : std::string_view{},
        selected_qop, request.method, *uri, request.entity_body);
    if (!constant_time_equal(to_lower_ascii(*response),
                             expected_response)) {
        return authentication_failure(AuthError::AuthenticationFailed);
    }

    const auto now = impl_->clock();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto found = impl_->nonces.find(*nonce);
    if (found == impl_->nonces.end()) {
        return authentication_failure(AuthError::NonceUnknown);
    }

    Impl::NonceRecord& record = found->second;
    if (!constant_time_equal(record.realm, impl_->realm)) {
        return authentication_failure(AuthError::NonceRealmMismatch);
    }
    if (!constant_time_equal(record.opaque, *opaque)) {
        return authentication_failure(AuthError::OpaqueMismatch);
    }
    if (now >= record.expires_at) {
        AuthResult result;
        result.error = AuthError::NonceExpired;
        result.stale = true;
        return result;
    }
    if (record.uses >= record.max_uses) {
        return authentication_failure(AuthError::NonceUseLimit);
    }
    if (selected_qop.has_value() &&
        nonce_count <= record.last_nc) {
        return authentication_failure(AuthError::NonceReplay);
    }

    if (selected_qop.has_value()) {
        record.last_nc = nonce_count;
    }
    ++record.uses;

    AuthResult result;
    result.authenticated = true;
    result.error = AuthError::None;
    result.username = user->username;
    return result;
}

}  // namespace sip_digest
