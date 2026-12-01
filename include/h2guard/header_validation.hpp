#pragma once

#include "h2guard/types.hpp"

#include <cctype>
#include <string>
#include <unordered_set>
#include <vector>

namespace h2guard {

namespace detail {

inline bool is_token_character(unsigned char value) {
    if ((value >= 'a' && value <= 'z') || (value >= '0' && value <= '9')) {
        return true;
    }
    switch (value) {
    case '!': case '#': case '$': case '%': case '&': case '\'':
    case '*': case '+': case '-': case '.': case '^': case '_':
    case '`': case '|': case '~':
        return true;
    default:
        return false;
    }
}

inline std::string trim_outer_whitespace(const std::string& value) {
    std::size_t begin = 0;
    while (begin < value.size() &&
           (value[begin] == ' ' || value[begin] == '\t')) {
        ++begin;
    }
    std::size_t end = value.size();
    while (end > begin &&
           (value[end - 1] == ' ' || value[end - 1] == '\t')) {
        --end;
    }
    return value.substr(begin, end - begin);
}

inline std::string to_lower_ascii(std::string value) {
    for (char& character : value) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character + ('a' - 'A'));
        }
    }
    return value;
}

} // namespace detail

inline Result validate_header_block(const std::vector<HeaderField>& headers,
                                   bool request_block,
                                   const Limits& limits) {
    static const std::unordered_set<std::string> forbidden_hop_by_hop = {
        "connection",
        "transfer-encoding",
        "keep-alive",
        "upgrade",
        "proxy-connection"
    };
    static const std::unordered_set<std::string> allowed_request_pseudos = {
        ":method", ":scheme", ":authority", ":path", ":protocol"
    };

    bool regular_header_started = false;
    std::unordered_set<std::string> seen_pseudo;
    std::string method;
    bool has_authority = false;
    bool has_scheme = false;
    bool has_path = false;
    bool has_method = false;

    for (const HeaderField& header : headers) {
        const std::string& name = header.name;
        const std::string& value = header.value;

        if (name.size() > limits.max_header_name_bytes ||
            value.size() > limits.max_header_value_bytes) {
            return Result(ErrorCode::HeaderStringTooLong,
                          "header name or value exceeds configured byte limit");
        }

        for (char raw_character : name) {
            const unsigned char character = static_cast<unsigned char>(raw_character);
            if (character >= 'A' && character <= 'Z') {
                return Result(ErrorCode::HeaderNameUppercase,
                              "HTTP/2 header names must be lowercase",
                              0);
            }
        }

        bool name_valid = !name.empty();
        std::size_t name_start = 0;
        if (!name.empty() && name[0] == ':') {
            if (name.size() < 2) {
                name_valid = false;
            }
            name_start = 1;
        }
        for (std::size_t index = name_start; index < name.size() && name_valid; ++index) {
            if (!detail::is_token_character(static_cast<unsigned char>(name[index]))) {
                name_valid = false;
            }
        }
        if (!name_valid) {
            return Result(ErrorCode::InvalidHeaderName, "invalid HTTP/2 header name");
        }

        for (char raw_character : value) {
            const unsigned char character = static_cast<unsigned char>(raw_character);
            if (character == '\r' || character == '\n' || character == '\0' ||
                (character < 0x20U && character != '\t') || character == 0x7FU) {
                return Result(ErrorCode::HeaderValueInjection,
                              "header value contains CR, LF, NUL or control octet");
            }
        }

        if (!name.empty() && name[0] == ':') {
            if (!request_block) {
                return Result(ErrorCode::PseudoHeaderInTrailer,
                              "trailer blocks must not contain pseudo-header fields");
            }
            if (regular_header_started) {
                return Result(ErrorCode::PseudoHeaderAfterRegular,
                              "pseudo-header appears after a regular header");
            }
            if (!seen_pseudo.insert(name).second) {
                return Result(ErrorCode::DuplicatePseudoHeader,
                              "duplicate pseudo-header: " + name);
            }
            if (allowed_request_pseudos.find(name) == allowed_request_pseudos.end()) {
                return Result(ErrorCode::UnknownPseudoHeader,
                              "unknown client pseudo-header: " + name);
            }
            if (name == ":method") {
                has_method = true;
                method = value;
            } else if (name == ":authority") {
                has_authority = true;
            } else if (name == ":scheme") {
                has_scheme = true;
            } else if (name == ":path") {
                has_path = true;
            }
            continue;
        }

        regular_header_started = true;

        if (forbidden_hop_by_hop.find(name) != forbidden_hop_by_hop.end()) {
            return Result(ErrorCode::ForbiddenHopByHop,
                          "forbidden connection-specific header: " + name);
        }
        if (name == "te") {
            const std::string normalized =
                detail::to_lower_ascii(detail::trim_outer_whitespace(value));
            if (normalized != "trailers") {
                return Result(ErrorCode::InvalidTeHeader,
                              "TE header may only contain the trailers coding");
            }
        }
    }

    if (request_block && limits.require_request_pseudos) {
        if (!has_method || !has_authority) {
            return Result(ErrorCode::MissingPseudoHeader,
                          "request requires :method and :authority");
        }
        if (method != "CONNECT" && (!has_scheme || !has_path)) {
            return Result(ErrorCode::MissingPseudoHeader,
                          "non-CONNECT request requires :scheme and :path");
        }
    }

    return Result::success();
}

} // namespace h2guard
