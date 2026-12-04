#include "gs2/oid.hpp"

#include <limits>

namespace gs2 {

namespace {

constexpr std::uint64_t kU64Max = (std::numeric_limits<std::uint64_t>::max)();

void appendBase128(std::uint64_t value, std::vector<std::uint8_t>& out) {
    std::uint8_t buffer[16];
    std::size_t count = 0;
    do {
        buffer[count++] = static_cast<std::uint8_t>(value & 0x7F);
        value >>= 7;
    } while (value != 0);
    while (count > 0) {
        const std::uint8_t group = buffer[--count];
        out.push_back(count == 0 ? group : static_cast<std::uint8_t>(group | 0x80));
    }
}

void appendDotted(std::uint64_t value, std::string& dotted) {
    if (!dotted.empty()) {
        dotted.push_back('.');
    }
    dotted += std::to_string(value);
}

}  // namespace

Gs2Error Oid::fromDotted(std::string_view dotted, Oid& oid) {
    if (dotted.empty()) {
        return Gs2Error::InvalidOid;
    }

    std::vector<std::uint64_t> arcs;
    std::size_t start = 0;
    while (start <= dotted.size()) {
        const std::size_t end = dotted.find('.', start);
        const std::string_view token =
            dotted.substr(start, end == std::string_view::npos
                                        ? std::string_view::npos
                                        : end - start);
        if (token.empty() || token.size() > 20) {
            return Gs2Error::InvalidOid;
        }
        std::uint64_t value = 0;
        for (char ch : token) {
            if (ch < '0' || ch > '9') {
                return Gs2Error::InvalidOid;
            }
            if (value > (kU64Max - static_cast<unsigned>(ch - '0')) / 10) {
                return Gs2Error::InvalidOid;
            }
            value = value * 10 + static_cast<unsigned>(ch - '0');
        }
        if (token.size() > 1 && token[0] == '0') {
            return Gs2Error::InvalidOid;  // non-minimal arc spelling
        }
        arcs.push_back(value);
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }

    if (arcs.size() < 2 || arcs[0] > 2) {
        return Gs2Error::InvalidOid;
    }
    if (arcs[0] < 2 && arcs[1] > 39) {
        return Gs2Error::InvalidOid;
    }

    std::vector<std::uint8_t> encoded;
    encoded.push_back(static_cast<std::uint8_t>(arcs[0] * 40 + arcs[1]));
    for (std::size_t i = 2; i < arcs.size(); ++i) {
        appendBase128(arcs[i], encoded);
    }

    oid.content_ = std::move(encoded);
    oid.dotted_.assign(dotted.data(), dotted.size());
    return Gs2Error::Ok;
}

Gs2Error Oid::fromContent(std::vector<std::uint8_t> content, Oid& oid) {
    if (content.empty()) {
        return Gs2Error::InvalidOid;
    }

    const std::size_t size = content.size();
    std::size_t pos = 0;

    auto readArc = [&](std::uint64_t& value) -> Gs2Error {
        const std::size_t start = pos;
        value = 0;
        while (true) {
            if (pos >= size) {
                return Gs2Error::InvalidOid;  // continuation without terminator
            }
            const std::uint8_t byte = content[pos++];
            if (pos == start + 1 && byte == 0x80) {
                return Gs2Error::InvalidOid;  // non-minimal base-128 encoding
            }
            if (value > (kU64Max >> 7)) {
                return Gs2Error::InvalidOid;
            }
            value = (value << 7) | (byte & 0x7F);
            if ((byte & 0x80) == 0) {
                return Gs2Error::Ok;
            }
        }
    };

    std::uint64_t first = 0;
    Gs2Error error = readArc(first);
    if (error != Gs2Error::Ok) {
        return error;
    }

    std::vector<std::uint64_t> decoded;
    if (first < 40) {
        decoded.push_back(0);
        decoded.push_back(first);
    } else if (first < 80) {
        decoded.push_back(1);
        decoded.push_back(first - 40);
    } else {
        decoded.push_back(2);
        decoded.push_back(first - 80);
    }
    while (pos < size) {
        std::uint64_t arc = 0;
        error = readArc(arc);
        if (error != Gs2Error::Ok) {
            return error;
        }
        decoded.push_back(arc);
    }

    if (decoded[0] > 2 || (decoded[0] < 2 && decoded[1] > 39)) {
        return Gs2Error::InvalidOid;
    }

    std::string dotted;
    for (std::uint64_t arc : decoded) {
        appendDotted(arc, dotted);
    }

    oid.content_ = std::move(content);
    oid.dotted_ = std::move(dotted);
    return Gs2Error::Ok;
}

}  // namespace gs2
