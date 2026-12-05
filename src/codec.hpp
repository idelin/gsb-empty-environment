// Internal helpers for udif_guard: big-endian decoding, checked arithmetic,
// base64 and the small XML <data> scanner. Header-only, standard C++17.

#ifndef UDIF_GUARD_SRC_CODEC_HPP
#define UDIF_GUARD_SRC_CODEC_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace udif_guard::codec {

inline std::uint16_t be16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                      static_cast<std::uint16_t>(p[1]));
}

inline std::uint32_t be32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline std::uint64_t be64(const std::uint8_t* p) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value = (value << 8) | static_cast<std::uint64_t>(p[i]);
    }
    return value;
}

inline bool add_u64(std::uint64_t a, std::uint64_t b, std::uint64_t* out) {
    if (a > static_cast<std::uint64_t>(-1) - b) {
        return false;
    }
    *out = a + b;
    return true;
}

inline bool mul_u64(std::uint64_t a, std::uint64_t b, std::uint64_t* out) {
    if (b != 0 && a > static_cast<std::uint64_t>(-1) / b) {
        return false;
    }
    *out = a * b;
    return true;
}

inline void append_be32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

inline void append_be64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (int i = 7; i >= 0; --i) {
        out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
    }
}

inline void append_be16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

// Decodes standard padded base64 (whitespace and line breaks are ignored).
// Returns false on an invalid character or malformed padding; decoded bytes
// produced before the error are still returned.
inline std::vector<std::uint8_t> base64_decode(const std::string& input,
                                                bool* ok = nullptr) {
    constexpr auto b64_value = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        if (c == '=') return -2;
        return -1;
    };

    std::vector<std::uint8_t> output;
    std::uint32_t accumulator = 0;
    int bits = 0;
    int padding_seen = 0;
    bool valid = true;

    for (char raw_char : input) {
        unsigned char uc = static_cast<unsigned char>(raw_char);
        if (uc == '\n' || uc == '\r' || uc == '\t' || uc == ' ' || uc == '\f') {
            continue;
        }
        int value = b64_value(uc);
        if (value == -1) {
            valid = false;
            continue;
        }
        if (value == -2) {  // '='
            padding_seen += 1;
            if (padding_seen > 2) valid = false;
            continue;
        }
        if (padding_seen != 0) {
            valid = false;  // Data after padding.
            continue;
        }
        accumulator = (accumulator << 6) | static_cast<std::uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            output.push_back(static_cast<std::uint8_t>(
                (accumulator >> bits) & 0xFFu));
            accumulator &= (1u << bits) - 1u;
        }
    }

    // Residual bit counts for well-formed padded groups:
    //   1 trailing byte  -> two data sextets + "==" -> 4 residual bits
    //   2 trailing bytes -> three data sextets + "="  -> 2 residual bits
    if (padding_seen == 1 && bits != 2) valid = false;
    if (padding_seen == 2 && bits != 4) valid = false;
    if (padding_seen != 0 && bits > 0 && accumulator != 0) {
        valid = false;  // Non-zero unused trailing bits.
    }
    // Missing padding (padding_seen == 0 with bits != 0) is tolerated: the
    // scanner only needs the mish magic and complete 40-byte entries.
    if (ok != nullptr) *ok = valid;
    return output;
}

struct XmlDataBlock {
    std::string text;
    // Key name of the enclosing plist <array> section (e.g. "blkx" or
    // "plst"); empty when the <data> is not inside an array.
    std::string context;
};

// Extracts every <data>...</data> element from an XML plist together with the
// key of the <array> section that contains it. The scanner is deliberately
// small and allocation-light; plist tags are ASCII and nest only through
// dict/array elements in the metadata we care about.
inline std::vector<XmlDataBlock> extract_data_blocks(const std::uint8_t* xml,
                                                     std::size_t xml_len) {
    std::vector<XmlDataBlock> blocks;
    if (xml == nullptr || xml_len == 0) return blocks;

    const std::string text(reinterpret_cast<const char*>(xml), xml_len);
    std::vector<std::string> array_stack;
    std::string last_key;
    std::size_t pos = 0;

    while (pos < text.size()) {
        std::size_t lt = text.find('<', pos);
        if (lt == std::string::npos) break;
        std::size_t gt = text.find('>', lt);
        if (gt == std::string::npos) break;

        std::string tag = text.substr(lt + 1, gt - lt - 1);
        while (!tag.empty() && (tag[0] == ' ' || tag[0] == '\t' ||
                                tag[0] == '\r' || tag[0] == '\n')) {
            tag.erase(tag.begin());
        }

        if (tag.rfind("key>", 0) == 0 || tag == "key") {
            std::size_t content_begin = gt + 1;
            std::size_t key_close = text.find("</key>", content_begin);
            if (key_close == std::string::npos) break;
            last_key = text.substr(content_begin, key_close - content_begin);
            pos = key_close + 6;
            continue;
        }

        if (tag == "array" || tag.rfind("array ", 0) == 0) {
            array_stack.push_back(last_key);
        } else if (tag == "/array") {
            if (!array_stack.empty()) array_stack.pop_back();
        } else if (tag == "data" || tag.rfind("data ", 0) == 0) {
            std::size_t close = text.find("</data>", gt + 1);
            if (close == std::string::npos) break;
            XmlDataBlock block;
            block.text = text.substr(gt + 1, close - (gt + 1));
            block.context = array_stack.empty() ? last_key
                                                : array_stack.back();
            blocks.push_back(std::move(block));
            pos = close + 7;
            continue;
        }

        pos = gt + 1;
    }
    return blocks;
}

inline std::string json_escape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char ch : value) {
        unsigned char uc = static_cast<unsigned char>(ch);
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (uc < 0x20) {
                    static const char* kHex = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(kHex[uc >> 4]);
                    out.push_back(kHex[uc & 0x0F]);
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    return out;
}

}  // namespace udif_guard::codec

#endif  // UDIF_GUARD_SRC_CODEC_HPP
