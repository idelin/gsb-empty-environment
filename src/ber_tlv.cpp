#include "emv/ber_tlv.hpp"

#include <unordered_set>

namespace emv {
namespace {

constexpr std::uint8_t kConstructedMask = 0x20;

Bytes normalize_constructed_bit(const Bytes& tag) {
    Bytes result = tag;
    if (!result.empty()) {
        result[0] = static_cast<std::uint8_t>(result[0] & ~kConstructedMask);
    }
    return result;
}

bool is_critical_tag(const Bytes& canonical) {
    static const std::unordered_set<std::string> critical = {
        "4F", "5A", "82", "8F", "90", "92", "93",
        "9F26", "9F27", "9F32", "9F37",
        "9F46", "9F47", "9F48", "9F4A", "9F4B"
    };
    return critical.count(hex(canonical)) != 0;
}

bool must_be_constructed(const Bytes& tag) {
    static const std::unordered_set<std::string> constructed = {
        "61", "6F", "70", "77", "A5", "A6", "A7"
    };
    return constructed.count(hex(tag)) != 0;
}

Result<Bytes> parse_tag(const Bytes& input, std::size_t& position,
                        std::size_t end) {
    if (position >= end) {
        return Result<Bytes>::failure(ErrorCode::MalformedTlv,
                                      "truncated tag");
    }

    Bytes tag;
    tag.push_back(input[position++]);

    if ((tag[0] & 0x1F) != 0x1F) {
        return Result<Bytes>::success(std::move(tag));
    }

    if (position >= end) {
        return Result<Bytes>::failure(ErrorCode::MalformedTlv,
                                      "truncated multi-byte tag");
    }

    const std::uint8_t second = input[position++];
    if ((second & 0x7F) == 0) {
        return Result<Bytes>::failure(ErrorCode::NonMinimalTag,
                                      "non-minimal multi-byte tag");
    }

    tag.push_back(second);
    if ((second & 0x80) == 0) {
        return Result<Bytes>::success(std::move(tag));
    }

    if (position >= end) {
        return Result<Bytes>::failure(ErrorCode::MalformedTlv,
                                      "truncated three-byte tag");
    }

    const std::uint8_t third = input[position++];
    if ((third & 0x80) != 0) {
        return Result<Bytes>::failure(
            ErrorCode::UnsupportedTagEncoding,
            "tags longer than three bytes are not supported");
    }

    tag.push_back(third);
    return Result<Bytes>::success(std::move(tag));
}

Result<std::size_t> parse_length(const Bytes& input, std::size_t& position,
                                 std::size_t end) {
    if (position >= end) {
        return Result<std::size_t>::failure(ErrorCode::MalformedTlv,
                                           "truncated length");
    }

    const std::uint8_t first = input[position++];
    if (first <= 0x7F) {
        return Result<std::size_t>::success(
            static_cast<std::size_t>(first));
    }

    if (first == 0x80) {
        return Result<std::size_t>::failure(
            ErrorCode::UnsupportedLength,
            "indefinite BER lengths are not permitted");
    }

    if (first == 0x81) {
        if (position >= end) {
            return Result<std::size_t>::failure(ErrorCode::MalformedTlv,
                                               "truncated 0x81 length");
        }
        const std::size_t length = input[position++];
        if (length < 0x80) {
            return Result<std::size_t>::failure(
                ErrorCode::NonMinimalLength,
                "0x81 length must not encode a value below 0x80");
        }
        return Result<std::size_t>::success(length);
    }

    if (first == 0x82) {
        if (end - position < 2) {
            return Result<std::size_t>::failure(ErrorCode::MalformedTlv,
                                               "truncated 0x82 length");
        }
        const std::size_t length =
            (static_cast<std::size_t>(input[position]) << 8) |
            static_cast<std::size_t>(input[position + 1]);
        position += 2;
        if (length < 0x100) {
            return Result<std::size_t>::failure(
                ErrorCode::NonMinimalLength,
                "0x82 length must not encode a value below 0x100");
        }
        return Result<std::size_t>::success(length);
    }

    return Result<std::size_t>::failure(
        ErrorCode::UnsupportedLength,
        "only lengths 0x00..0x7F, 0x81 and 0x82 are supported");
}

class Parser {
public:
    explicit Parser(const ParseOptions& options) : options_(options) {}

    Result<std::vector<Tlv>> parse_scope(const Bytes& input,
                                         std::size_t begin,
                                         std::size_t end,
                                         std::size_t depth) {
        if (depth > options_.max_depth) {
            return Result<std::vector<Tlv>>::failure(
                ErrorCode::TlvLimitExceeded, "TLV nesting limit exceeded");
        }

        std::vector<Tlv> result;
        std::unordered_set<std::string> critical_tags;
        std::size_t position = begin;

        while (position < end) {
            auto tag = parse_tag(input, position, end);
            if (!tag.ok()) {
                return Result<std::vector<Tlv>>::failure(
                    tag.status.code, tag.status.message);
            }

            if (nodes_ >= options_.max_nodes) {
                return Result<std::vector<Tlv>>::failure(
                    ErrorCode::TlvLimitExceeded,
                    "TLV node limit exceeded");
            }
            ++nodes_;

            const bool constructed = is_constructed_tag(tag.value);
            const Bytes canonical = normalize_constructed_bit(tag.value);

            if (is_critical_tag(canonical)) {
                if (constructed) {
                    return Result<std::vector<Tlv>>::failure(
                        ErrorCode::InvalidTagForm,
                        "constructed form used for critical primitive tag " +
                            hex(tag.value));
                }
                if (!critical_tags.insert(hex(canonical)).second) {
                    return Result<std::vector<Tlv>>::failure(
                        ErrorCode::DuplicateTag,
                        "duplicate critical tag in the same scope: " +
                            hex(canonical));
                }
            }

            if (must_be_constructed(tag.value) && !constructed) {
                return Result<std::vector<Tlv>>::failure(
                    ErrorCode::InvalidTagForm,
                    "EMV template has a primitive form: " +
                        hex(tag.value));
            }

            auto length = parse_length(input, position, end);
            if (!length.ok()) {
                return Result<std::vector<Tlv>>::failure(
                    length.status.code, length.status.message);
            }

            if (length.value > end - position) {
                return Result<std::vector<Tlv>>::failure(
                    ErrorCode::MalformedTlv,
                    "TLV value extends beyond the enclosing scope");
            }

            Tlv node;
            node.tag = tag.value;
            node.constructed = constructed;
            const std::size_t value_end = position + length.value;
            node.value.insert(node.value.end(), input.begin() + position,
                              input.begin() + value_end);

            if (constructed) {
                auto children =
                    parse_scope(input, position, value_end, depth + 1);
                if (!children.ok()) {
                    return Result<std::vector<Tlv>>::failure(
                        children.status.code, children.status.message);
                }
                node.children = std::move(children.value);
            }

            position = value_end;
            result.push_back(std::move(node));
        }

        return Result<std::vector<Tlv>>::success(std::move(result));
    }

private:
    ParseOptions options_;
    std::size_t nodes_ = 0;
};

void collect_tags(const std::vector<Tlv>& roots, const Bytes& wanted,
                  std::vector<const Tlv*>& matches) {
    for (const Tlv& node : roots) {
        if (node.tag == wanted) {
            matches.push_back(&node);
        }
        collect_tags(node.children, wanted, matches);
    }
}

}  // namespace

Result<std::vector<Tlv>> parse_ber_tlv(const Bytes& input,
                                       const ParseOptions& options) {
    Parser parser(options);
    auto roots = parser.parse_scope(input, 0, input.size(), 0);
    if (!roots.ok()) {
        return roots;
    }
    return roots;
}

Bytes encode_length(std::size_t length) {
    if (length <= 0x7F) {
        return Bytes{static_cast<std::uint8_t>(length)};
    }
    if (length <= 0xFF) {
        return Bytes{0x81, static_cast<std::uint8_t>(length)};
    }
    if (length <= 0xFFFF) {
        return Bytes{0x82, static_cast<std::uint8_t>((length >> 8) & 0xFF),
                     static_cast<std::uint8_t>(length & 0xFF)};
    }
    return {};
}

Bytes encode_tlv(const Bytes& tag, const Bytes& value) {
    Bytes result = tag;
    Bytes encoded_length = encode_length(value.size());
    result.insert(result.end(), encoded_length.begin(), encoded_length.end());
    result.insert(result.end(), value.begin(), value.end());
    return result;
}

bool is_constructed_tag(const Bytes& tag) {
    return !tag.empty() &&
           (tag[0] & static_cast<std::uint8_t>(kConstructedMask)) != 0;
}

std::vector<const Tlv*> find_tags(const std::vector<Tlv>& roots,
                                  const Bytes& tag) {
    std::vector<const Tlv*> matches;
    collect_tags(roots, tag, matches);
    return matches;
}

Result<Bytes> find_unique_tag(const std::vector<Tlv>& roots,
                              const Bytes& tag) {
    auto matches = find_tags(roots, tag);
    if (matches.empty()) {
        return Result<Bytes>::failure(
            ErrorCode::MissingTag, "required tag is absent: " + hex(tag));
    }
    if (matches.size() != 1) {
        return Result<Bytes>::failure(
            ErrorCode::AmbiguousTag,
            "tag occurs in multiple scopes or data sets: " + hex(tag));
    }
    return Result<Bytes>::success(matches.front()->value);
}

Result<std::vector<Bytes>> parse_tag_list(const Bytes& input) {
    std::vector<Bytes> tags;
    std::unordered_set<std::string> seen;
    std::size_t position = 0;
    while (position < input.size()) {
        auto tag = parse_tag(input, position, input.size());
        if (!tag.ok()) {
            return Result<std::vector<Bytes>>::failure(tag.status.code,
                                                       tag.status.message);
        }
        if (!seen.insert(hex(tag.value)).second) {
            return Result<std::vector<Bytes>>::failure(
                ErrorCode::DuplicateTag,
                "duplicate tag in static authentication tag list: " +
                    hex(tag.value));
        }
        tags.push_back(std::move(tag.value));
    }
    return Result<std::vector<Bytes>>::success(std::move(tags));
}

}  // namespace emv
