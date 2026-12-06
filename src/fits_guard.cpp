#include "fits_guard/fits_guard.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>
#include <utility>

namespace fitsguard {

namespace {

constexpr std::size_t kCardSize = 80;
constexpr std::size_t kBlockSize = 2880;
constexpr std::size_t kStop = static_cast<std::size_t>(-1);

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i64 = std::int64_t;

bool checkedAddU64(u64 a, u64 b, u64& out) {
    if (a > std::numeric_limits<u64>::max() - b) {
        return false;
    }
    out = a + b;
    return true;
}

bool checkedMulU64(u64 a, u64 b, u64& out) {
    if (b != 0 && a > std::numeric_limits<u64>::max() / b) {
        return false;
    }
    out = a * b;
    return true;
}

// Round x up to a multiple of alignment (a must be a power of two-ish small
// constant; overflow is detected).
bool alignUpU64(u64 x, u64 alignment, u64& out) {
    if (x > std::numeric_limits<u64>::max() - (alignment - 1)) {
        return false;
    }
    out = (x + alignment - 1) / alignment * alignment;
    return true;
}

std::string trimSpaces(const std::string& s) {
    std::size_t begin = 0;
    while (begin < s.size() && s[begin] == ' ') {
        ++begin;
    }
    std::size_t end = s.size();
    while (end > begin && s[end - 1] == ' ') {
        --end;
    }
    return s.substr(begin, end - begin);
}

std::size_t firstNonSpace(const std::string& s) {
    std::size_t i = 0;
    while (i < s.size() && s[i] == ' ') {
        ++i;
    }
    return i;
}

// Parse a FITS integer value field. Stops at an inline comment introduced by
// '/' and rejects trailing garbage. Range is the signed 64-bit range.
bool parseIntegerField(const std::string& field, i64& out) {
    std::size_t i = firstNonSpace(field);
    if (i >= field.size()) {
        return false;
    }
    bool negative = false;
    if (field[i] == '+' || field[i] == '-') {
        negative = (field[i] == '-');
        ++i;
    }
    u64 magnitude = 0;
    bool anyDigit = false;
    for (; i < field.size() && field[i] >= '0' && field[i] <= '9'; ++i) {
        anyDigit = true;
        u64 digit = static_cast<u64>(field[i] - '0');
        if (magnitude > (std::numeric_limits<u64>::max() - digit) / 10) {
            return false;
        }
        magnitude = magnitude * 10 + digit;
    }
    if (!anyDigit) {
        return false;
    }
    while (i < field.size() && field[i] == ' ') {
        ++i;
    }
    if (i < field.size() && field[i] != '/') {
        return false;
    }
    const u64 maxPositive = static_cast<u64>(std::numeric_limits<i64>::max());
    if (negative) {
        if (magnitude > maxPositive + 1) {
            return false;
        }
        out = (magnitude == maxPositive + 1)
                  ? std::numeric_limits<i64>::min()
                  : -static_cast<i64>(magnitude);
    } else {
        if (magnitude > maxPositive) {
            return false;
        }
        out = static_cast<i64>(magnitude);
    }
    return true;
}

bool parseLogicalField(const std::string& field, bool& out) {
    std::size_t i = firstNonSpace(field);
    if (i >= field.size()) {
        return false;
    }
    char value = field[i];
    if (value != 'T' && value != 'F') {
        return false;
    }
    ++i;
    while (i < field.size() && field[i] == ' ') {
        ++i;
    }
    if (i < field.size() && field[i] != '/') {
        return false;
    }
    out = (value == 'T');
    return true;
}

// Parse a FITS quoted string value. Doubled quotes ('') are an escaped quote.
bool parseStringField(const std::string& field, std::string& out) {
    std::size_t i = firstNonSpace(field);
    if (i >= field.size() || field[i] != '\'') {
        return false;
    }
    ++i;
    std::string content;
    bool closed = false;
    while (i < field.size()) {
        char c = field[i];
        if (c == '\'') {
            if (i + 1 < field.size() && field[i + 1] == '\'') {
                content.push_back('\'');
                i += 2;
                continue;
            }
            closed = true;
            ++i;
            break;
        }
        content.push_back(c);
        ++i;
    }
    if (!closed) {
        return false;
    }
    while (i < field.size() && field[i] == ' ') {
        ++i;
    }
    if (i < field.size() && field[i] != '/') {
        return false;
    }
    out = trimSpaces(content);
    return true;
}

bool isTypeCode(char c) {
    return c == 'L' || c == 'B' || c == 'I' || c == 'J' || c == 'K' ||
           c == 'E' || c == 'D' || c == 'C' || c == 'M' || c == 'A' ||
           c == 'X';
}

u64 typeElementBytes(char type) {
    switch (type) {
    case 'L':
    case 'B':
    case 'A':
        return 1;
    case 'I':
        return 2;
    case 'J':
    case 'E':
        return 4;
    case 'K':
    case 'D':
    case 'C':
        return 8;
    case 'M':
        return 16;
    case 'X':
    default:
        return 1;
    }
}

struct TformSpec {
    bool ok = false;
    char type = '\0';
    u64 repeat = 1;
    bool variable = false;
    char descriptorKind = '\0'; // 'P' or 'Q'
    u32 descriptorBytes = 0;
    u64 elementBytes = 0;
    u64 width = 0; // Bytes occupied in one table row.
};

// Parse a TFORM value such as "12J", "80A", "12X", "PJ", "QD" or the
// tolerant "PI(3)" annotation form. All arithmetic is checked.
TformSpec parseTform(const std::string& raw) {
    TformSpec spec;
    std::string s = trimSpaces(raw);
    std::size_t i = 0;
    u64 repeat = 0;
    bool hasRepeat = false;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
        hasRepeat = true;
        u64 digit = static_cast<u64>(s[i] - '0');
        if (repeat > (std::numeric_limits<u64>::max() - digit) / 10) {
            return spec;
        }
        repeat = repeat * 10 + digit;
        ++i;
    }

    if (i < s.size() && (s[i] == 'P' || s[i] == 'Q')) {
        if (i + 1 >= s.size() || !isTypeCode(s[i + 1])) {
            return spec;
        }
        spec.variable = true;
        spec.descriptorKind = s[i];
        spec.descriptorBytes = (s[i] == 'P') ? 8u : 16u;
        ++i; // consume P/Q
    }

    if (i >= s.size() || !isTypeCode(s[i])) {
        return spec;
    }
    spec.type = s[i];
    ++i; // consume type code; trailing annotations such as "(max)" are ignored.

    spec.elementBytes = typeElementBytes(spec.type);

    if (spec.variable) {
        // A variable-length cell stores exactly one descriptor in the row.
        spec.repeat = 1;
        spec.width = static_cast<u64>(spec.descriptorBytes);
    } else if (spec.type == 'X') {
        // For X the repeat count is the number of bits; fields are packed.
        u64 bits = hasRepeat ? repeat : 1;
        spec.repeat = bits;
        if (bits > std::numeric_limits<u64>::max() - 7) {
            return spec;
        }
        spec.width = (bits + 7) / 8;
    } else {
        u64 count = hasRepeat ? repeat : 1;
        spec.repeat = count;
        if (!checkedMulU64(count, spec.elementBytes, spec.width)) {
            return spec;
        }
    }
    spec.ok = true;
    return spec;
}

bool readBe32(const u8* base, std::size_t size, std::size_t off, u32& out) {
    if (off > size || size - off < 4) {
        return false;
    }
    out = (static_cast<u32>(base[off]) << 24) |
          (static_cast<u32>(base[off + 1]) << 16) |
          (static_cast<u32>(base[off + 2]) << 8) |
          static_cast<u32>(base[off + 3]);
    return true;
}

bool readBe64(const u8* base, std::size_t size, std::size_t off, u64& out) {
    if (off > size || size - off < 8) {
        return false;
    }
    out = 0;
    for (int i = 0; i < 8; ++i) {
        out = (out << 8) | static_cast<u64>(base[off + i]);
    }
    return true;
}

bool parseIndexedName(const std::string& name, const std::string& prefix,
                      u64& index) {
    if (name.size() <= prefix.size() ||
        name.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    std::string tail = name.substr(prefix.size());
    if (tail.empty()) {
        return false;
    }
    u64 value = 0;
    for (char c : tail) {
        if (c < '0' || c > '9') {
            return false;
        }
        u64 digit = static_cast<u64>(c - '0');
        if (value > (std::numeric_limits<u64>::max() - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    index = value;
    return true;
}

struct Card {
    std::size_t offset = 0;
    std::array<u8, kCardSize> bytes{};
    std::string name;
    bool blank = false;
    bool comment = false;
    bool end = false;
};

class Validator {
public:
    Validator(const u8* data, std::size_t size, Options options)
        : data_(data), size_(size), options_(std::move(options)) {}

    Report run() {
        report_.input_bytes = size_;
        if (data_ == nullptr) {
            if (size_ != 0) {
                addError(0, ErrorCode::NullInput, "",
                         "null input pointer with non-zero size");
            } else {
                addError(0, ErrorCode::EmptyInput, "", "input buffer is empty");
            }
            report_.valid = false;
            return report_;
        }
        if (size_ == 0) {
            addError(0, ErrorCode::EmptyInput, "", "input buffer is empty");
            report_.valid = false;
            return report_;
        }
        if (options_.max_input_bytes != 0 &&
            static_cast<u64>(size_) > options_.max_input_bytes) {
            addError(0, ErrorCode::InputTooLarge, "",
                     "input size " + std::to_string(size_) + " exceeds limit " +
                         std::to_string(options_.max_input_bytes));
            report_.valid = false;
            return report_;
        }

        std::size_t position = 0;
        u32 hduIndex = 0;
        while (position < size_) {
            if (hduIndex >= options_.max_hdu_count) {
                addError(hduIndex, ErrorCode::TooManyHdus, "",
                         "more than " +
                             std::to_string(options_.max_hdu_count) +
                             " HDUs in input");
                break;
            }
            std::size_t next = validateHdu(position, hduIndex);
            ++hduIndex;
            if (next == kStop) {
                break;
            }
            position = next;
        }

        report_.valid = report_.errors.empty();
        return report_;
    }

private:
    const u8* data_;
    std::size_t size_;
    Options options_;
    Report report_;

    void addError(u32 hduIndex, ErrorCode code, const std::string& keyword,
                  const std::string& message) {
        report_.errors.push_back(
            ValidationError{hduIndex, code, keyword, message});
    }

    const Keyword* findKeyword(const std::vector<Keyword>& keywords,
                              const std::string& name) const {
        for (const Keyword& keyword : keywords) {
            if (keyword.name == name) {
                return &keyword;
            }
        }
        return nullptr;
    }

    // Scan one HDU starting at `position` (2880-aligned). Returns the offset
    // of the next HDU, or kStop when the boundary cannot be determined.
    std::size_t validateHdu(std::size_t position, u32 hduIndex) {
        HduInfo info;
        info.index = hduIndex;
        info.header_offset = position;
        report_.hdus.push_back(std::move(info));
        HduInfo* hdu = &report_.hdus.back();

        // ---- Phase 1: fixed-width card scan up to END -------------------
        std::vector<Card> cards;
        std::size_t cursor = position;
        std::size_t endSlot = kStop;

        while (true) {
            if (cursor >= size_) {
                addError(hduIndex, ErrorCode::MissingEndCard, "END",
                         "reached end of input before an END card");
                return kStop;
            }
            if (cursor + kCardSize > size_) {
                addError(hduIndex, ErrorCode::TruncatedHeader, "",
                         "final 80-byte header card is truncated");
                return kStop;
            }

            Card card;
            card.offset = cursor;
            std::memcpy(card.bytes.data(), data_ + cursor, kCardSize);

            if (options_.strict_card_ascii) {
                for (std::size_t i = 0; i < kCardSize; ++i) {
                    u8 byte = card.bytes[i];
                    if (byte < 0x20 || byte == 0x7F) {
                        addError(hduIndex, ErrorCode::ControlCharacter, "",
                                 "control character 0x" +
                                     hexByte(byte) + " in header card at byte " +
                                     std::to_string(i));
                        break;
                    }
                    if (byte > 0x7E) {
                        addError(hduIndex, ErrorCode::NonAsciiCardByte, "",
                                 "non-ASCII byte 0x" + hexByte(byte) +
                                     " in header card at byte " +
                                     std::to_string(i));
                        break;
                    }
                }
            }

            std::string name(reinterpret_cast<const char*>(card.bytes.data()),
                            8);
            while (!name.empty() && name.back() == ' ') {
                name.pop_back();
            }
            card.name = name;

            if (name.empty()) {
                bool allSpaces = true;
                for (u8 byte : card.bytes) {
                    if (byte != ' ') {
                        allSpaces = false;
                        break;
                    }
                }
                card.blank = true;
                if (!allSpaces) {
                    addError(hduIndex, ErrorCode::MalformedCard, "",
                             "empty keyword field with non-space card bytes");
                }
                cards.push_back(std::move(card));
                cursor += kCardSize;
                continue;
            }

            for (char ch : name) {
                bool validChar = (ch >= 'A' && ch <= 'Z') ||
                                 (ch >= '0' && ch <= '9') || ch == '-' ||
                                 ch == '_';
                if (!validChar) {
                    addError(hduIndex, ErrorCode::InvalidKeywordCharacter,
                              name, "keyword contains illegal character '" +
                                       std::string(1, ch) + "'");
                    break;
                }
            }

            if (name == "END") {
                for (std::size_t i = 8; i < kCardSize; ++i) {
                    if (card.bytes[i] != ' ') {
                        addError(hduIndex, ErrorCode::MalformedCard, "END",
                                 "non-space bytes inside the END card image");
                        break;
                    }
                }
                card.end = true;
                cards.push_back(std::move(card));
                endSlot = cards.size() - 1;
                cursor += kCardSize;
                break;
            }

            if (name == "COMMENT" || name == "HISTORY") {
                card.comment = true;
                cards.push_back(std::move(card));
                cursor += kCardSize;
                continue;
            }

            if (card.bytes[8] != '=') {
                addError(hduIndex, ErrorCode::MalformedCard, name,
                         "value card is missing '=' at column 9");
            }
            if (card.bytes[9] != ' ') {
                addError(hduIndex, ErrorCode::MalformedCard, name,
                         "expected a space after '=' at column 10");
            }

            cards.push_back(std::move(card));
            cursor += kCardSize;
        }

        // ---- Phase 2: header span and post-END padding -------------------
        u64 cardsThroughEnd = static_cast<u64>(endSlot + 1);
        u64 headerCardBytes = 0;
        if (!checkedMulU64(cardsThroughEnd, kCardSize, headerCardBytes)) {
            addError(hduIndex, ErrorCode::TruncatedHeader, "",
                     "header card count overflow");
            return kStop;
        }
        u64 headerArea = 0;
        if (!alignUpU64(headerCardBytes, kBlockSize, headerArea)) {
            addError(hduIndex, ErrorCode::TruncatedHeader, "",
                     "header block alignment overflow");
            return kStop;
        }
        u64 remainingFromHdu = static_cast<u64>(size_ - position);
        if (headerArea > remainingFromHdu) {
            addError(hduIndex, ErrorCode::TruncatedHeader, "END",
                     "2880-byte header block ending at END is truncated");
            return kStop;
        }
        hdu->header_area_bytes = static_cast<std::size_t>(headerArea);
        hdu->data_offset = position + hdu->header_area_bytes;

        if (options_.strict_end_padding) {
            std::size_t paddingBegin =
                position + static_cast<std::size_t>(headerCardBytes);
            std::size_t paddingEnd = position + hdu->header_area_bytes;
            for (std::size_t p = paddingBegin; p < paddingEnd; ++p) {
                if (data_[p] != ' ') {
                    addError(hduIndex, ErrorCode::TrailingBytesAfterEnd, "END",
                             "non-space bytes found in header padding after "
                             "END card (possible card smuggling)");
                    break;
                }
            }
        }

        // ---- Phase 3: decode keyword values and detect duplicates --------
        std::vector<Keyword> keywords;
        std::map<std::string, u32> seenScalar;
        std::map<u64, u32> seenAxis;
        std::map<u64, u32> seenTform;

        static const std::array<const char*, 8> kScalarKeywords = {
            "SIMPLE", "XTENSION", "BITPIX", "NAXIS",
            "PCOUNT", "GCOUNT", "TFIELDS", "THEAP"};

        for (const Card& card : cards) {
            Keyword keyword;
            keyword.name = card.name;
            keyword.card_index =
                static_cast<u32>((card.offset - position) / kCardSize);

            if (!card.blank && !card.comment && !card.end) {
                std::string field(
                    reinterpret_cast<const char*>(card.bytes.data() + 10),
                    70);
                keyword.raw_value_field = trimSpaces(field);
                std::size_t valueStart = firstNonSpace(field);
                if (valueStart < field.size() && field[valueStart] == '\'') {
                    std::string value;
                    if (parseStringField(field, value)) {
                        keyword.value_kind = Keyword::ValueKind::String;
                        keyword.string_value = value;
                    } else {
                        addError(hduIndex, ErrorCode::InvalidStringValue,
                                 card.name,
                                 "malformed quoted string value");
                    }
                } else if (valueStart < field.size() &&
                           (field[valueStart] == 'T' ||
                            field[valueStart] == 'F')) {
                    bool logical = false;
                    if (parseLogicalField(field, logical)) {
                        keyword.value_kind = Keyword::ValueKind::Logical;
                        keyword.logical_value = logical;
                    } else {
                        addError(hduIndex, ErrorCode::InvalidLogicalValue,
                                  card.name,
                                  "logical value must be T or F");
                    }
                } else if (valueStart < field.size() &&
                           (field[valueStart] == '+' ||
                            field[valueStart] == '-' ||
                            (field[valueStart] >= '0' &&
                             field[valueStart] <= '9'))) {
                    i64 integer = 0;
                    if (parseIntegerField(field, integer)) {
                        keyword.value_kind = Keyword::ValueKind::Integer;
                        keyword.integer_value = integer;
                    } else {
                        addError(hduIndex, ErrorCode::InvalidIntegerValue,
                                 card.name,
                                 "integer value is out of range or malformed");
                    }
                } else if (!keyword.raw_value_field.empty()) {
                    addError(hduIndex, ErrorCode::MalformedCard, card.name,
                             "unrecognized keyword value syntax");
                }
            }
            keywords.push_back(std::move(keyword));

            if (card.blank || card.comment || card.end) {
                continue;
            }

            bool governedScalar = false;
            for (const char* scalar : kScalarKeywords) {
                if (card.name == scalar) {
                    governedScalar = true;
                    break;
                }
            }
            if (governedScalar) {
                auto [it, inserted] =
                    seenScalar.emplace(card.name, keyword.card_index);
                if (!inserted) {
                    addError(hduIndex, ErrorCode::DuplicateKeyword, card.name,
                             "duplicate " + card.name + " declaration at "
                             "cards " +
                                 std::to_string(it->second) + " and " +
                                 std::to_string(keyword.card_index));
                }
            }

            u64 index = 0;
            if (parseIndexedName(card.name, "NAXIS", index)) {
                auto [it, inserted] = seenAxis.emplace(index, keyword.card_index);
                if (!inserted) {
                    addError(hduIndex, ErrorCode::DuplicateKeyword, card.name,
                             "duplicate NAXIS" + std::to_string(index) +
                                 " declaration");
                }
            }
            if (parseIndexedName(card.name, "TFORM", index)) {
                auto [it, inserted] =
                    seenTform.emplace(index, keyword.card_index);
                if (!inserted) {
                    addError(hduIndex, ErrorCode::DuplicateKeyword, card.name,
                             "duplicate TFORM" + std::to_string(index) +
                                 " declaration");
                }
            }
        }

        // ---- Phase 4: HDU kind and keyword order / presence --------------
        std::string kind;
        if (hduIndex == 0) {
            kind = "PRIMARY";
            const Keyword* simple = findKeyword(keywords, "SIMPLE");
            if (simple == nullptr) {
                addError(hduIndex, ErrorCode::MissingRequiredKeyword, "SIMPLE",
                         "primary HDU requires SIMPLE");
            } else {
                if (simple->card_index != 0) {
                    addError(hduIndex, ErrorCode::KeywordOrder, "SIMPLE",
                             "SIMPLE must be the first card of the primary "
                             "header (found at card " +
                                 std::to_string(simple->card_index) + ")");
                }
                if (simple->value_kind != Keyword::ValueKind::Logical) {
                    addError(hduIndex, ErrorCode::InvalidLogicalValue, "SIMPLE",
                             "SIMPLE value must be logical T");
                } else if (!simple->logical_value) {
                    addError(hduIndex, ErrorCode::SimpleNotTrue, "SIMPLE",
                             "SIMPLE must be T for a conformant FITS file");
                }
            }
        } else {
            const Keyword* xtension = findKeyword(keywords, "XTENSION");
            if (xtension == nullptr) {
                addError(hduIndex, ErrorCode::MissingRequiredKeyword,
                         "XTENSION",
                         "extension HDU requires an XTENSION keyword");
                kind = "UNKNOWN";
            } else {
                if (xtension->card_index != 0) {
                    addError(hduIndex, ErrorCode::ExtensionFirstKeyword,
                             "XTENSION",
                             "XTENSION must be the first card of an extension "
                             "header");
                }
                if (xtension->value_kind != Keyword::ValueKind::String) {
                    addError(hduIndex, ErrorCode::InvalidStringValue,
                             "XTENSION", "XTENSION must be a quoted string");
                    kind = "UNKNOWN";
                } else if (xtension->string_value == "IMAGE") {
                    kind = "IMAGE";
                } else if (xtension->string_value == "TABLE") {
                    kind = "TABLE";
                } else if (xtension->string_value == "BINTABLE") {
                    kind = "BINTABLE";
                } else {
                    kind = "UNKNOWN";
                    if (!options_.allow_unknown_extensions) {
                        addError(hduIndex, ErrorCode::UnsupportedXtension,
                                 "XTENSION",
                                 "unsupported XTENSION value '" +
                                     xtension->string_value + "'");
                    }
                }
            }
        }
        hdu->kind = kind;

        // ---- Phase 5: BITPIX / NAXIS / dimensions -----------------------
        i64 bitpix = 0;
        bool bitpixValid = false;
        if (const Keyword* bitpixKeyword = findKeyword(keywords, "BITPIX")) {
            if (bitpixKeyword->value_kind != Keyword::ValueKind::Integer) {
                addError(hduIndex, ErrorCode::InvalidIntegerValue, "BITPIX",
                         "BITPIX must be an integer");
            } else {
                bitpix = bitpixKeyword->integer_value;
                static const i64 kAllowedBitpix[] = {
                    8, 16, 32, 64, -32, -64};
                bool allowed = false;
                for (i64 candidate : kAllowedBitpix) {
                    if (candidate == bitpix) {
                        allowed = true;
                        break;
                    }
                }
                if (!allowed) {
                    addError(hduIndex, ErrorCode::IllegalBitpix, "BITPIX",
                             "BITPIX=" + std::to_string(bitpix) +
                                 " is illegal; allowed values are "
                                 "8, 16, 32, 64, -32, -64");
                } else {
                    bitpixValid = true;
                }
                hdu->bitpix = static_cast<int>(bitpix);
            }
        } else {
            addError(hduIndex, ErrorCode::MissingRequiredKeyword, "BITPIX",
                     "HDU header requires BITPIX");
        }

        i64 axisCount = -1;
        bool axisCountValid = false;
        if (const Keyword* naxisKeyword = findKeyword(keywords, "NAXIS")) {
            if (naxisKeyword->value_kind != Keyword::ValueKind::Integer) {
                addError(hduIndex, ErrorCode::InvalidIntegerValue, "NAXIS",
                         "NAXIS must be an integer");
            } else {
                axisCount = naxisKeyword->integer_value;
                if (axisCount < 0) {
                    addError(hduIndex, ErrorCode::NegativeDimension, "NAXIS",
                             "NAXIS must be non-negative, got " +
                                 std::to_string(axisCount));
                } else if (static_cast<u64>(axisCount) > options_.max_axes) {
                    addError(hduIndex, ErrorCode::TooManyAxes, "NAXIS",
                             "NAXIS=" + std::to_string(axisCount) +
                                 " exceeds max_axes=" +
                                 std::to_string(options_.max_axes));
                } else {
                    axisCountValid = true;
                }
            }
        } else {
            addError(hduIndex, ErrorCode::MissingRequiredKeyword, "NAXIS",
                     "HDU header requires NAXIS");
        }

        if (axisCountValid) {
            hdu->naxis.assign(static_cast<std::size_t>(axisCount), 0);
            for (i64 axis = 1; axis <= axisCount; ++axis) {
                std::string name = "NAXIS" + std::to_string(axis);
                const Keyword* dimension = findKeyword(keywords, name);
                if (dimension == nullptr) {
                    addError(hduIndex, ErrorCode::MissingRequiredKeyword,
                             name, name + " is required when NAXIS=" +
                                              std::to_string(axisCount));
                    continue;
                }
                if (dimension->value_kind != Keyword::ValueKind::Integer) {
                    addError(hduIndex, ErrorCode::InvalidIntegerValue, name,
                             name + " must be an integer");
                    continue;
                }
                i64 value = dimension->integer_value;
                if (value < 0) {
                    addError(hduIndex, ErrorCode::NegativeDimension, name,
                             name + "=" + std::to_string(value) +
                                 " is negative");
                } else if (static_cast<u64>(value) > options_.max_dimension) {
                    addError(hduIndex, ErrorCode::DimensionTooLarge, name,
                             name + "=" + std::to_string(value) +
                                 " exceeds max_dimension=" +
                                 std::to_string(options_.max_dimension));
                }
                hdu->naxis[static_cast<std::size_t>(axis - 1)] = value;
            }

            for (const Keyword& keyword : keywords) {
                u64 axisIndex = 0;
                if (parseIndexedName(keyword.name, "NAXIS", axisIndex) &&
                    axisIndex > static_cast<u64>(axisCount)) {
                    addError(hduIndex, ErrorCode::UnexpectedAxisKeyword,
                             keyword.name,
                             keyword.name +
                                 " declares an axis beyond NAXIS=" +
                                 std::to_string(axisCount));
                }
            }
        }

        // Canonical relative order of the mandatory structural chain. The
        // primary chain starts with SIMPLE (also required at card 0 above);
        // extension chains start with XTENSION.
        bool checkOrder = (hduIndex != 0) || options_.enforce_primary_order;
        if (checkOrder) {
            std::vector<std::string> chain;
            chain.push_back(hduIndex == 0 ? "SIMPLE" : "XTENSION");
            chain.push_back("BITPIX");
            chain.push_back("NAXIS");
            if (axisCountValid) {
                for (i64 axis = 1; axis <= axisCount; ++axis) {
                    chain.push_back("NAXIS" + std::to_string(axis));
                }
            }
            checkChainOrder(hduIndex, keywords, chain);
        }

        // ---- Phase 6: PCOUNT / GCOUNT / THEAP ---------------------------
        i64 pcount = 0;
        i64 gcount = 1;
        bool hasTheap = false;
        i64 theap = 0;

        if (const Keyword* keyword = findKeyword(keywords, "PCOUNT")) {
            if (keyword->value_kind != Keyword::ValueKind::Integer) {
                addError(hduIndex, ErrorCode::InvalidIntegerValue, "PCOUNT",
                         "PCOUNT must be an integer");
            } else if (keyword->integer_value < 0) {
                addError(hduIndex, ErrorCode::NegativeKeywordValue, "PCOUNT",
                         "PCOUNT must be non-negative");
            } else {
                pcount = keyword->integer_value;
                hdu->pcount = pcount;
            }
        }

        if (const Keyword* keyword = findKeyword(keywords, "GCOUNT")) {
            if (keyword->value_kind != Keyword::ValueKind::Integer) {
                addError(hduIndex, ErrorCode::InvalidIntegerValue, "GCOUNT",
                         "GCOUNT must be an integer");
            } else if (keyword->integer_value < 1) {
                addError(hduIndex, ErrorCode::InvalidGcount, "GCOUNT",
                         "GCOUNT must be >= 1");
            } else {
                gcount = keyword->integer_value;
                hdu->gcount = gcount;
            }
        }

        if (const Keyword* keyword = findKeyword(keywords, "THEAP")) {
            if (keyword->value_kind != Keyword::ValueKind::Integer) {
                addError(hduIndex, ErrorCode::InvalidIntegerValue, "THEAP",
                         "THEAP must be an integer");
            } else if (keyword->integer_value < 0) {
                addError(hduIndex, ErrorCode::NegativeKeywordValue, "THEAP",
                         "THEAP must be non-negative");
            } else {
                hasTheap = true;
                theap = keyword->integer_value;
                hdu->has_theap = true;
                hdu->theap = theap;
            }
        }

        if (hasTheap && pcount == 0) {
            addError(hduIndex, ErrorCode::TheapWithoutHeap, "THEAP",
                     "THEAP must not be present when PCOUNT is zero");
        }

        // ---- Phase 7: TABLE / BINTABLE TFIELDS + TFORM ------------------
        i64 tfields = 0;
        if (kind == "TABLE" || kind == "BINTABLE") {
            if (hdu->naxis.size() != 2) {
                addError(hduIndex, ErrorCode::TableAxisCount, "NAXIS",
                         kind + " requires exactly NAXIS=2 "
                                "(NAXIS1 row width, NAXIS2 row count)");
            }

            const Keyword* tfieldsKeyword = findKeyword(keywords, "TFIELDS");
            if (tfieldsKeyword == nullptr) {
                addError(hduIndex, ErrorCode::MissingRequiredKeyword,
                         "TFIELDS", kind + " requires TFIELDS");
            } else if (tfieldsKeyword->value_kind !=
                       Keyword::ValueKind::Integer) {
                addError(hduIndex, ErrorCode::InvalidIntegerValue, "TFIELDS",
                         "TFIELDS must be an integer");
            } else if (tfieldsKeyword->integer_value < 1) {
                addError(hduIndex, ErrorCode::TooManyTfields, "TFIELDS",
                         "TFIELDS must be >= 1");
            } else if (static_cast<u64>(tfieldsKeyword->integer_value) >
                       options_.max_tfields) {
                addError(hduIndex, ErrorCode::TooManyTfields, "TFIELDS",
                         "TFIELDS=" +
                             std::to_string(tfieldsKeyword->integer_value) +
                             " exceeds max_tfields=" +
                             std::to_string(options_.max_tfields));
            } else {
                tfields = tfieldsKeyword->integer_value;
                hdu->tfields = tfields;
            }

            if (tfields > 0) {
                u64 cumulativeWidth = 0;
                bool widthOverflow = false;
                for (i64 field = 1; field <= tfields; ++field) {
                    std::string name = "TFORM" + std::to_string(field);
                    const Keyword* tform = findKeyword(keywords, name);
                    if (tform == nullptr) {
                        addError(hduIndex,
                                 ErrorCode::MissingRequiredKeyword, name,
                                 name + " is required for TFIELDS=" +
                                     std::to_string(tfields));
                        continue;
                    }
                    if (tform->value_kind != Keyword::ValueKind::String) {
                        addError(hduIndex, ErrorCode::InvalidTform, name,
                                 "TFORMn must be a quoted string");
                        continue;
                    }

                    ColumnInfo column;
                    column.index = static_cast<u32>(field);
                    column.tform = tform->string_value;

                    if (kind == "BINTABLE") {
                        TformSpec spec = parseTform(tform->string_value);
                        if (!spec.ok) {
                            addError(hduIndex, ErrorCode::InvalidTform, name,
                                     "cannot parse TFORM value '" +
                                         tform->string_value + "'");
                            continue;
                        }
                        column.type_code = spec.type;
                        column.repeat = spec.repeat;
                        column.variable_length = spec.variable;
                        column.descriptor_kind = spec.descriptorKind;
                        column.descriptor_bytes = spec.descriptorBytes;
                        column.element_bytes = spec.elementBytes;
                        column.row_offset = cumulativeWidth;
                        column.row_width = spec.width;
                        u64 nextWidth = 0;
                        if (!checkedAddU64(cumulativeWidth, spec.width,
                                           nextWidth)) {
                            widthOverflow = true;
                            addError(hduIndex, ErrorCode::RowWidthMismatch,
                                     name, "TFORM widths overflow uint64");
                            break;
                        }
                        cumulativeWidth = nextWidth;
                    }
                    hdu->columns.push_back(column);
                }

                if (kind == "BINTABLE" && !widthOverflow &&
                    hdu->naxis.size() == 2 && hdu->naxis[0] >= 0) {
                    u64 declaredRowWidth = static_cast<u64>(hdu->naxis[0]);
                    if (cumulativeWidth != declaredRowWidth) {
                        addError(hduIndex, ErrorCode::RowWidthMismatch,
                                 "NAXIS1",
                                 "sum of TFORM field widths (" +
                                     std::to_string(cumulativeWidth) +
                                     ") does not equal NAXIS1 (" +
                                     std::to_string(declaredRowWidth) + ")");
                    }
                }
            }
        }

        hdu->keywords = std::move(keywords);

        // ---- Phase 8: overflow-safe volume formula -----------------------
        if (!bitpixValid || !axisCountValid) {
            // Boundary cannot be derived safely; stop walking the file.
            return kStop;
        }

        // NAXIS=0 is a null array with no NAXISi cards and zero data bytes;
        // for NAXIS>=1 the product starts at the multiplicative identity.
        u64 axisProduct = axisCount == 0 ? 0 : 1;
        for (i64 dimension : hdu->naxis) {
            if (dimension < 0) {
                return kStop;
            }
            u64 nextProduct = 0;
            if (!checkedMulU64(axisProduct, static_cast<u64>(dimension),
                               nextProduct)) {
                addError(hduIndex, ErrorCode::DimensionProductOverflow,
                         "NAXIS",
                         "product of NAXIS dimensions overflows uint64");
                return kStop;
            }
            axisProduct = nextProduct;
        }
        hdu->axis_product = axisProduct;

        u64 absBitpix = bitpix < 0 ? static_cast<u64>(-bitpix)
                                   : static_cast<u64>(bitpix);
        u64 bytesPerPixel = absBitpix / 8;

        u64 inner = 0;
        if (!checkedAddU64(axisProduct, static_cast<u64>(pcount), inner)) {
            addError(hduIndex, ErrorCode::SizeOverflow, "PCOUNT",
                     "PCOUNT + prod(NAXIS_i) overflows uint64");
            return kStop;
        }
        u64 scaledByGcount = 0;
        if (!checkedMulU64(bytesPerPixel, static_cast<u64>(gcount),
                           scaledByGcount)) {
            addError(hduIndex, ErrorCode::SizeOverflow, "GCOUNT",
                     "(|BITPIX|/8) * GCOUNT overflows uint64");
            return kStop;
        }
        u64 dataBytes = 0;
        if (!checkedMulU64(scaledByGcount, inner, dataBytes)) {
            addError(hduIndex, ErrorCode::SizeOverflow, "",
                     "(|BITPIX|/8) * GCOUNT * (PCOUNT + prod(NAXIS_i)) "
                     "overflows uint64");
            return kStop;
        }
        hdu->data_bytes = dataBytes;

        if (dataBytes > options_.max_declared_data_bytes) {
            addError(hduIndex, ErrorCode::QuotaExceeded, "",
                     "declared data volume " + std::to_string(dataBytes) +
                         " bytes exceeds per-HDU quota " +
                         std::to_string(options_.max_declared_data_bytes));
        }

        u64 available = static_cast<u64>(size_ - hdu->data_offset);
        if (dataBytes > available) {
            addError(hduIndex, ErrorCode::TruncatedDataBlock, "",
                     "declared data volume " + std::to_string(dataBytes) +
                         " bytes exceeds the " + std::to_string(available) +
                         " bytes remaining after the header");
            return kStop;
        }

        u64 paddedBlock = 0;
        if (!alignUpU64(dataBytes, kBlockSize, paddedBlock)) {
            addError(hduIndex, ErrorCode::SizeOverflow, "",
                     "2880-byte block alignment overflow");
            return kStop;
        }
        if (paddedBlock > available) {
            addError(hduIndex, ErrorCode::TruncatedDataBlock, "",
                     "the 2880-byte aligned data block (" +
                         std::to_string(paddedBlock) +
                         " bytes) is truncated; only " +
                         std::to_string(available) + " bytes remain");
            return kStop;
        }
        hdu->data_block_bytes = static_cast<std::size_t>(paddedBlock);

        // ---- Phase 9: BINTABLE heap descriptor validation ---------------
        u64 heapBase = hasTheap ? static_cast<u64>(theap) : axisProduct;
        hdu->heap_base = heapBase;

        if (kind == "BINTABLE" && pcount > 0) {
            if (hasTheap) {
                if (heapBase < axisProduct) {
                    addError(hduIndex, ErrorCode::TheapOutOfRange, "THEAP",
                             "THEAP=" + std::to_string(theap) +
                                 " precedes the end of the main table "
                                 "(NAXIS1*NAXIS2=" +
                                 std::to_string(axisProduct) + ")");
                }
                if (heapBase > dataBytes) {
                    addError(hduIndex, ErrorCode::TheapOutOfRange, "THEAP",
                             "THEAP=" + std::to_string(theap) +
                                 " points beyond the declared data unit (" +
                                 std::to_string(dataBytes) + " bytes)");
                }
            }
            if (options_.scan_heap) {
                scanHeapDescriptors(hdu, hdu->data_offset, hduIndex);
            }
        }

        return hdu->data_offset + hdu->data_block_bytes;
    }

    // Enforce that `names` appear in strictly increasing card order, ignoring
    // names that are absent (presence is reported elsewhere).
    void checkChainOrder(u32 hduIndex,
                         const std::vector<Keyword>& keywords,
                         const std::vector<std::string>& names) {
        std::int64_t previousSlot = -1;
        bool havePrevious = false;
        for (const std::string& name : names) {
            const Keyword* keyword = findKeyword(keywords, name);
            if (keyword == nullptr) {
                continue;
            }
            if (havePrevious &&
                static_cast<std::int64_t>(keyword->card_index) <=
                    previousSlot) {
                addError(hduIndex, ErrorCode::KeywordOrder, name,
                         name + " (card " +
                             std::to_string(keyword->card_index) +
                             ") appears out of canonical keyword order");
            }
            previousSlot = static_cast<std::int64_t>(keyword->card_index);
            havePrevious = true;
        }
    }

    void scanHeapDescriptors(HduInfo* hdu, std::size_t dataOffset,
                             u32 hduIndex) {
        if (hdu->naxis.size() != 2 || hdu->naxis[0] < 0 ||
            hdu->naxis[1] < 0) {
            return;
        }
        u64 rowWidth = static_cast<u64>(hdu->naxis[0]);
        u64 rowCount = static_cast<u64>(hdu->naxis[1]);
        u64 pcount = static_cast<u64>(hdu->pcount);
        u64 heapBase = hdu->heap_base;
        u64 cellsScanned = 0;

        for (u64 row = 0; row < rowCount; ++row) {
            for (const ColumnInfo& column : hdu->columns) {
                if (!column.variable_length) {
                    continue;
                }
                if (cellsScanned >= options_.max_heap_cells) {
                    addError(hduIndex, ErrorCode::HeapScanLimit,
                             "TFORM" + std::to_string(column.index),
                             "heap descriptor scan budget " +
                                 std::to_string(options_.max_heap_cells) +
                                 " exceeded; failing closed");
                    hdu->heap_cells_scanned = cellsScanned;
                    return;
                }
                ++cellsScanned;

                u64 descriptorRelative = 0;
                u64 rowStart = 0;
                if (!checkedMulU64(row, rowWidth, rowStart) ||
                    !checkedAddU64(rowStart, column.row_offset,
                                   descriptorRelative)) {
                    addError(hduIndex, ErrorCode::HeapOffsetOverflow,
                             "TFORM" + std::to_string(column.index),
                             "row/column offset arithmetic overflow");
                    continue;
                }
                std::size_t descriptorFileOffset =
                    dataOffset + static_cast<std::size_t>(descriptorRelative);

                i64 countSigned = 0;
                i64 offsetSigned = 0;
                if (column.descriptor_bytes == 8) {
                    u32 rawCount = 0;
                    u32 rawOffset = 0;
                    if (!readBe32(data_, size_, descriptorFileOffset,
                                  rawCount) ||
                        !readBe32(data_, size_, descriptorFileOffset + 4,
                                  rawOffset)) {
                        addError(hduIndex, ErrorCode::TruncatedDataBlock,
                                 "TFORM" + std::to_string(column.index),
                                 "P descriptor is truncated");
                        continue;
                    }
                    countSigned = static_cast<i64>(static_cast<std::int32_t>(
                        rawCount));
                    offsetSigned = static_cast<i64>(
                        static_cast<std::int32_t>(rawOffset));
                } else if (column.descriptor_bytes == 16) {
                    u64 rawCount = 0;
                    u64 rawOffset = 0;
                    if (!readBe64(data_, size_, descriptorFileOffset,
                                  rawCount) ||
                        !readBe64(data_, size_, descriptorFileOffset + 8,
                                  rawOffset)) {
                        addError(hduIndex, ErrorCode::TruncatedDataBlock,
                                 "TFORM" + std::to_string(column.index),
                                 "Q descriptor is truncated");
                        continue;
                    }
                    countSigned = static_cast<i64>(rawCount);
                    offsetSigned = static_cast<i64>(rawOffset);
                } else {
                    continue;
                }

                std::string columnName =
                    "TFORM" + std::to_string(column.index);

                // The standard leaves the meaning of negative descriptor
                // integers undefined; treat them as hostile input.
                if (countSigned < 0 || offsetSigned < 0) {
                    addError(hduIndex, ErrorCode::HeapNegativeDescriptor,
                             columnName,
                             "negative heap descriptor at row " +
                                 std::to_string(row) +
                                 ": count=" + std::to_string(countSigned) +
                                 ", heap_offset=" +
                                 std::to_string(offsetSigned));
                    continue;
                }

                u64 elementCount = static_cast<u64>(countSigned);
                u64 heapOffset = static_cast<u64>(offsetSigned);

                u64 arrayBytes = 0;
                if (!checkedMulU64(elementCount, column.element_bytes,
                                   arrayBytes)) {
                    addError(hduIndex, ErrorCode::HeapCountOverflow,
                             columnName,
                             "count=" + std::to_string(elementCount) +
                                 " * element_size=" +
                                 std::to_string(column.element_bytes) +
                                 " overflows uint64 at row " +
                                 std::to_string(row));
                    continue;
                }

                u64 endWithinHeap = 0;
                if (!checkedAddU64(heapOffset, arrayBytes, endWithinHeap)) {
                    addError(hduIndex, ErrorCode::HeapOffsetOverflow,
                             columnName,
                             "heap_offset + array byte length wraps uint64 "
                             "at row " +
                                 std::to_string(row));
                    continue;
                }

                // Task invariant: offset + payload must stay inside the
                // PCOUNT heap span.
                if (endWithinHeap > pcount) {
                    addError(hduIndex, ErrorCode::HeapArrayOutOfBounds,
                             columnName,
                             "heap array at row " + std::to_string(row) +
                                 ": offset=" + std::to_string(heapOffset) +
                                 " + bytes=" + std::to_string(arrayBytes) +
                                 " ends at " + std::to_string(endWithinHeap) +
                                 ", beyond PCOUNT=" +
                                 std::to_string(pcount));
                    continue;
                }

                // Absolute data-unit check after adding THEAP: this is the
                // cross-HDU / file boundary guard.
                u64 absoluteEnd = 0;
                if (!checkedAddU64(heapBase, endWithinHeap, absoluteEnd)) {
                    addError(hduIndex, ErrorCode::HeapOffsetOverflow,
                             columnName,
                             "THEAP + heap extent wraps uint64 at row " +
                                 std::to_string(row));
                    continue;
                }
                if (absoluteEnd > hdu->data_bytes) {
                    addError(hduIndex, ErrorCode::HeapArrayOutOfBounds,
                             columnName,
                             "heap array at row " + std::to_string(row) +
                                 " ends at data offset " +
                                 std::to_string(absoluteEnd) +
                                 " beyond HDU data size " +
                                 std::to_string(hdu->data_bytes) +
                                 " (cross-HDU out-of-bounds)");
                    continue;
                }
            }
        }
        hdu->heap_cells_scanned = cellsScanned;
    }

    static std::string hexByte(u8 value) {
        static const char* digits = "0123456789ABCDEF";
        std::string result = "0x";
        result.push_back(digits[(value >> 4) & 0x0F]);
        result.push_back(digits[value & 0x0F]);
        return result;
    }
};

} // namespace

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::Ok: return "OK";
    case ErrorCode::EmptyInput: return "EMPTY_INPUT";
    case ErrorCode::NullInput: return "NULL_INPUT";
    case ErrorCode::InputTooLarge: return "INPUT_TOO_LARGE";
    case ErrorCode::IoError: return "IO_ERROR";
    case ErrorCode::TooManyHdus: return "TOO_MANY_HDUS";
    case ErrorCode::TruncatedHeader: return "TRUNCATED_HEADER";
    case ErrorCode::MissingEndCard: return "MISSING_END_CARD";
    case ErrorCode::ControlCharacter: return "CONTROL_CHARACTER";
    case ErrorCode::NonAsciiCardByte: return "NON_ASCII_CARD_BYTE";
    case ErrorCode::MalformedCard: return "MALFORMED_CARD";
    case ErrorCode::InvalidKeywordCharacter:
        return "INVALID_KEYWORD_CHARACTER";
    case ErrorCode::TrailingBytesAfterEnd:
        return "TRAILING_BYTES_AFTER_END";
    case ErrorCode::MissingRequiredKeyword:
        return "MISSING_REQUIRED_KEYWORD";
    case ErrorCode::DuplicateKeyword: return "DUPLICATE_KEYWORD";
    case ErrorCode::KeywordOrder: return "KEYWORD_ORDER";
    case ErrorCode::ExtensionFirstKeyword:
        return "EXTENSION_FIRST_KEYWORD";
    case ErrorCode::SimpleNotTrue: return "SIMPLE_NOT_TRUE";
    case ErrorCode::InvalidLogicalValue: return "INVALID_LOGICAL_VALUE";
    case ErrorCode::InvalidStringValue: return "INVALID_STRING_VALUE";
    case ErrorCode::InvalidIntegerValue: return "INVALID_INTEGER_VALUE";
    case ErrorCode::IllegalBitpix: return "ILLEGAL_BITPIX";
    case ErrorCode::NegativeDimension: return "NEGATIVE_DIMENSION";
    case ErrorCode::TooManyAxes: return "TOO_MANY_AXES";
    case ErrorCode::DimensionTooLarge: return "DIMENSION_TOO_LARGE";
    case ErrorCode::UnexpectedAxisKeyword:
        return "UNEXPECTED_AXIS_KEYWORD";
    case ErrorCode::DimensionProductOverflow:
        return "DIMENSION_PRODUCT_OVERFLOW";
    case ErrorCode::NegativeKeywordValue: return "NEGATIVE_KEYWORD_VALUE";
    case ErrorCode::InvalidGcount: return "INVALID_GCOUNT";
    case ErrorCode::SizeOverflow: return "SIZE_OVERFLOW";
    case ErrorCode::QuotaExceeded: return "QUOTA_EXCEEDED";
    case ErrorCode::TruncatedDataBlock: return "TRUNCATED_DATA_BLOCK";
    case ErrorCode::UnsupportedXtension: return "UNSUPPORTED_XTENSION";
    case ErrorCode::TableAxisCount: return "TABLE_AXIS_COUNT";
    case ErrorCode::TooManyTfields: return "TOO_MANY_TFIELDS";
    case ErrorCode::InvalidTform: return "INVALID_TFORM";
    case ErrorCode::RowWidthMismatch: return "ROW_WIDTH_MISMATCH";
    case ErrorCode::TheapWithoutHeap: return "THEAP_WITHOUT_HEAP";
    case ErrorCode::TheapOutOfRange: return "THEAP_OUT_OF_RANGE";
    case ErrorCode::HeapNegativeDescriptor:
        return "HEAP_NEGATIVE_DESCRIPTOR";
    case ErrorCode::HeapCountOverflow: return "HEAP_COUNT_OVERFLOW";
    case ErrorCode::HeapOffsetOverflow: return "HEAP_OFFSET_OVERFLOW";
    case ErrorCode::HeapArrayOutOfBounds:
        return "HEAP_ARRAY_OUT_OF_BOUNDS";
    case ErrorCode::HeapScanLimit: return "HEAP_SCAN_LIMIT";
    }
    return "UNKNOWN_ERROR";
}

const char* error_code_text(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::Ok: return "no error";
    case ErrorCode::EmptyInput: return "input buffer is empty";
    case ErrorCode::NullInput: return "null input pointer";
    case ErrorCode::InputTooLarge: return "input exceeds configured size limit";
    case ErrorCode::IoError: return "file I/O failure";
    case ErrorCode::TooManyHdus: return "too many HDUs";
    case ErrorCode::TruncatedHeader: return "header block is truncated";
    case ErrorCode::MissingEndCard: return "END card missing";
    case ErrorCode::ControlCharacter:
        return "control character in header card";
    case ErrorCode::NonAsciiCardByte:
        return "non-ASCII byte in header card";
    case ErrorCode::MalformedCard: return "malformed 80-byte header card";
    case ErrorCode::InvalidKeywordCharacter:
        return "keyword contains illegal character";
    case ErrorCode::TrailingBytesAfterEnd:
        return "non-space bytes after END card";
    case ErrorCode::MissingRequiredKeyword:
        return "required FITS keyword missing";
    case ErrorCode::DuplicateKeyword: return "duplicate keyword declaration";
    case ErrorCode::KeywordOrder: return "required keywords out of order";
    case ErrorCode::ExtensionFirstKeyword:
        return "XTENSION is not the first extension card";
    case ErrorCode::SimpleNotTrue: return "SIMPLE is not logical T";
    case ErrorCode::InvalidLogicalValue: return "invalid logical keyword value";
    case ErrorCode::InvalidStringValue: return "invalid quoted string value";
    case ErrorCode::InvalidIntegerValue: return "invalid integer keyword value";
    case ErrorCode::IllegalBitpix: return "BITPIX value not permitted";
    case ErrorCode::NegativeDimension: return "negative NAXIS dimension";
    case ErrorCode::TooManyAxes: return "NAXIS exceeds axis limit";
    case ErrorCode::DimensionTooLarge: return "NAXIS dimension too large";
    case ErrorCode::UnexpectedAxisKeyword:
        return "NAXISi index exceeds NAXIS count";
    case ErrorCode::DimensionProductOverflow:
        return "NAXIS dimension product overflows";
    case ErrorCode::NegativeKeywordValue:
        return "keyword value must be non-negative";
    case ErrorCode::InvalidGcount: return "GCOUNT must be at least 1";
    case ErrorCode::SizeOverflow: return "volume arithmetic overflow";
    case ErrorCode::QuotaExceeded: return "declared volume exceeds quota";
    case ErrorCode::TruncatedDataBlock:
        return "data block truncated or smaller than declared volume";
    case ErrorCode::UnsupportedXtension:
        return "XTENSION type is not supported";
    case ErrorCode::TableAxisCount:
        return "TABLE/BINTABLE requires NAXIS=2";
    case ErrorCode::TooManyTfields: return "TFIELDS exceeds limit";
    case ErrorCode::InvalidTform: return "TFORMn value cannot be parsed";
    case ErrorCode::RowWidthMismatch:
        return "sum of TFORM widths differs from NAXIS1";
    case ErrorCode::TheapWithoutHeap:
        return "THEAP set while PCOUNT is zero";
    case ErrorCode::TheapOutOfRange:
        return "THEAP offset outside the data unit";
    case ErrorCode::HeapNegativeDescriptor:
        return "negative P/Q heap descriptor value";
    case ErrorCode::HeapCountOverflow:
        return "heap array count times element size overflows";
    case ErrorCode::HeapOffsetOverflow:
        return "heap offset arithmetic wraps";
    case ErrorCode::HeapArrayOutOfBounds:
        return "heap array escapes the PCOUNT/THEAP heap region";
    case ErrorCode::HeapScanLimit:
        return "heap descriptor scan budget exhausted";
    }
    return "unknown error";
}

const ValidationError* Report::findError(ErrorCode code) const noexcept {
    for (const ValidationError& error : errors) {
        if (error.code == code) {
            return &error;
        }
    }
    return nullptr;
}

const HduInfo* Report::hdu(std::uint32_t index) const noexcept {
    for (const HduInfo& hdu : hdus) {
        if (hdu.index == index) {
            return &hdu;
        }
    }
    return nullptr;
}

std::string Report::describe() const {
    std::ostringstream out;
    out << "fits_guard: " << (valid ? "PASS" : "BLOCK")
        << " input_bytes=" << input_bytes << " hdus=" << hdus.size() << "\n";
    for (const HduInfo& hdu : hdus) {
        out << "  HDU #" << hdu.index << " " << hdu.kind
            << " header_offset=" << hdu.header_offset
            << " header_bytes=" << hdu.header_area_bytes
            << " data_offset=" << hdu.data_offset
            << " bitpix=" << hdu.bitpix << " naxis=[";
        for (std::size_t i = 0; i < hdu.naxis.size(); ++i) {
            if (i != 0) {
                out << ",";
            }
            out << hdu.naxis[i];
        }
        out << "] pcount=" << hdu.pcount << " gcount=" << hdu.gcount
            << " tfields=" << hdu.tfields << " data_bytes=" << hdu.data_bytes
            << " block_bytes=" << hdu.data_block_bytes;
        if (hdu.kind == "BINTABLE") {
            out << " heap_base=" << hdu.heap_base
                << " heap_cells=" << hdu.heap_cells_scanned
                << " columns=" << hdu.columns.size();
        }
        out << "\n";
    }
    for (const ValidationError& error : errors) {
        out << "  ERROR [HDU #" << error.hdu_index << "] "
            << error_code_name(error.code);
        if (!error.keyword.empty()) {
            out << " (" << error.keyword << ")";
        }
        out << ": " << error.message << "\n";
    }
    return out.str();
}

Report validate(const std::uint8_t* data, std::size_t size,
                const Options& options) {
    Validator validator(data, size, options);
    return validator.run();
}

Report validate(const std::vector<std::uint8_t>& bytes,
                const Options& options) {
    return validate(bytes.data(), bytes.size(), options);
}

Report validateFile(const std::string& path, const Options& options) {
    Report report;
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        report.errors.push_back(
            ValidationError{0, ErrorCode::IoError, "",
                            "cannot open FITS file: " + path});
        report.valid = false;
        return report;
    }
    try {
        file.seekg(0, std::ios::end);
        std::streamoff length = file.tellg();
        if (length < 0) {
            report.errors.push_back(
                ValidationError{0, ErrorCode::IoError, "",
                                "cannot determine file size: " + path});
            report.valid = false;
            return report;
        }
        file.seekg(0, std::ios::beg);
        std::vector<std::uint8_t> buffer(static_cast<std::size_t>(length));
        if (length > 0) {
            file.read(reinterpret_cast<char*>(buffer.data()), length);
            if (!file.good()) {
                report.errors.push_back(
                    ValidationError{0, ErrorCode::IoError, "",
                                    "failed reading FITS file: " + path});
                report.valid = false;
                return report;
            }
        }
        return validate(buffer, options);
    } catch (const std::exception& ex) {
        report.errors.push_back(
            ValidationError{0, ErrorCode::IoError, "",
                            std::string("file validation failed: ") +
                                ex.what()});
        report.valid = false;
        return report;
    }
}

} // namespace fitsguard
