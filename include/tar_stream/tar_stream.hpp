// tar_stream.hpp - zero-dependency, embeddable, streaming TAR parser (C++20).
//
// The parser is a push state machine: feed arbitrary byte ranges (one byte at
// a time, random slices or whole blocks) and receive entry metadata and file
// data slices through a Handler. Every reported error carries an absolute
// 0-based byte offset into the archive stream, so identical byte streams parsed
// with different chunkings produce identical metadata, payloads and error
// offsets.
//
// Memory usage is bounded by the current 512-byte header, the current PAX
// record/attribute table and the (persistent) global PAX table. File payload is
// never buffered: data slices point directly into the caller's feed buffer and
// are valid only for the duration of the Handler callback.

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tarstream {

inline constexpr std::size_t BLOCK_SIZE = 512;
inline constexpr std::size_t CHECKSUM_OFFSET = 148;
inline constexpr std::size_t CHECKSUM_LENGTH = 8;

// ---------------------------------------------------------------------------
// Errors
// ---------------------------------------------------------------------------

enum class ErrorKind {
    None = 0,
    Truncated,             // stream ended before a complete block/entry/marker
    InvalidChecksum,       // neither unsigned nor signed octal checksum matches
    InvalidOctal,          // an octal header field contains non-octal garbage
    IntegerOverflow,       // a Base-256/octal/decimal value does not fit uint64
    PaxSyntax,             // PAX record length / key=value grammar violation
    PaxValue,              // a typed PAX value (size/uid/...) is invalid
    SparseMap,             // malformed GNU.sparse.map (bad number/negative/odd)
    SparseOverlap,         // sparse extents overlap
    SparseRange,           // sparse extent escapes logical/stored size or overflows
    UnsafePath,            // caller SecurityPolicy rejected a path/link
    InvalidBlockSequence,  // e.g. a non-zero block follows the first EOF zero block
};

inline const char* errorKindName(ErrorKind kind) {
    switch (kind) {
    case ErrorKind::None: return "none";
    case ErrorKind::Truncated: return "truncated";
    case ErrorKind::InvalidChecksum: return "invalid_checksum";
    case ErrorKind::InvalidOctal: return "invalid_octal";
    case ErrorKind::IntegerOverflow: return "integer_overflow";
    case ErrorKind::PaxSyntax: return "pax_syntax";
    case ErrorKind::PaxValue: return "pax_value";
    case ErrorKind::SparseMap: return "sparse_map";
    case ErrorKind::SparseOverlap: return "sparse_overlap";
    case ErrorKind::SparseRange: return "sparse_range";
    case ErrorKind::UnsafePath: return "unsafe_path";
    case ErrorKind::InvalidBlockSequence: return "invalid_block_sequence";
    }
    return "unknown";
}

struct Error {
    ErrorKind kind = ErrorKind::None;
    std::uint64_t offset = 0;
    std::string message;
    std::string entry_name;

    bool ok() const { return kind == ErrorKind::None; }
    std::string to_string() const {
        std::string result = std::string("tar_stream: ") + errorKindName(kind);
        result += " at offset ";
        result += std::to_string(offset);
        if (!entry_name.empty()) {
            result += " (entry '";
            result += entry_name;
            result += "')";
        }
        if (!message.empty()) {
            result += ": ";
            result += message;
        }
        return result;
    }
};

// ---------------------------------------------------------------------------
// Security / path analysis
// ---------------------------------------------------------------------------

struct PathSafety {
    bool name_absolute = false;       // entry name starts with '/'
    bool name_has_parent = false;     // entry name contains a literal ".." component
    bool link_absolute = false;       // link target starts with '/'
    bool link_has_parent = false;     // link target contains a literal ".." component
    bool link_escapes_root = false;  // lexical resolution of the link leaves the archive root
};

struct SecurityPolicy {
    bool reject_absolute_name = false;
    bool reject_parent_name = false;
    bool reject_absolute_link = false;
    bool reject_parent_link = false;
    bool reject_escaping_link = false;
    bool reject_symlink = false;
};

struct Options {
    SecurityPolicy security;
};

// ---------------------------------------------------------------------------
// PAX / sparse data model (used by both the grammar helpers and the parser)
// ---------------------------------------------------------------------------

struct PaxRecord {
    std::string key;
    std::string value;
    std::uint64_t record_offset = 0;   // absolute offset of length digits
    std::uint64_t value_offset = 0;    // absolute offset of first value byte
    std::uint64_t end_offset = 0;       // absolute offset one past '\n'
};

struct SparseExtent {
    std::uint64_t offset = 0;                  // logical offset in reconstructed file
    std::uint64_t size = 0;                    // archived chunk length
    std::uint64_t offset_token_offset = 0;      // archive offset of the offset number
    std::uint64_t size_token_offset = 0;       // archive offset of the size number
};

struct SparseMap {
    std::vector<SparseExtent> extents;          // archive/map order
    std::uint64_t logical_size = 0;            // GNU.sparse.realsize/size or max end
    std::uint64_t value_offset = 0;            // archive offset of the map value
    bool valid = false;
};

namespace detail {

inline bool isZeroBlock(const std::uint8_t* block) {
    for (std::size_t i = 0; i < BLOCK_SIZE; ++i) {
        if (block[i] != 0) return false;
    }
    return true;
}

inline bool containsParentComponent(std::string_view path) {
    std::size_t start = 0;
    while (start <= path.size()) {
        std::size_t slash = path.find('/', start);
        std::string_view component = path.substr(
            start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
        if (component == "..") return true;
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
    return false;
}

// Lexically resolve a link target relative to the directory of the entry name.
// This is a pure string analysis: symlink chains and the host filesystem are
// intentionally not consulted; the embedding extractor remains responsible
// for final enforcement.
inline bool lexicalLinkEscapes(std::string_view entry_name, std::string_view link) {
    if (link.empty()) return false;
    if (link.front() == '/') return true;

    std::vector<std::string_view> stack;
    std::size_t dir_end = entry_name.find_last_of('/');
    std::string_view directory =
        dir_end == std::string_view::npos ? std::string_view{} : entry_name.substr(0, dir_end);

    auto ingest = [&](std::string_view component) -> bool {
        if (component.empty() || component == ".") return true;
        if (component == "..") {
            if (stack.empty()) return false;  // escapes the archive root
            stack.pop_back();
            return true;
        }
        stack.push_back(component);
        return true;
    };

    std::size_t start = 0;
    while (start <= directory.size()) {
        std::size_t slash = directory.find('/', start);
        std::string_view component =
            directory.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
        if (!ingest(component)) return true;
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }

    start = 0;
    while (start <= link.size()) {
        std::size_t slash = link.find('/', start);
        std::string_view component =
            link.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
        if (!ingest(component)) return true;
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
    return false;
}

inline PathSafety analyzePath(std::string_view name, std::string_view link) {
    PathSafety safety;
    safety.name_absolute = !name.empty() && name.front() == '/';
    safety.name_has_parent = containsParentComponent(name);
    safety.link_absolute = !link.empty() && link.front() == '/';
    safety.link_has_parent = containsParentComponent(link);
    if (!link.empty()) safety.link_escapes_root = lexicalLinkEscapes(name, link);
    return safety;
}

// ---------------------------------------------------------------------------
// Numeric field decoding: octal ASCII and GNU Base-256 (high marker bit 0x80).
// ---------------------------------------------------------------------------

enum class NumResult { Ok, Malformed, Overflow };

inline NumResult decodeOctal(const std::uint8_t* p, std::size_t n, std::uint64_t& out) {
    std::size_t i = 0;
    while (i < n && (p[i] == ' ' || p[i] == '\0')) ++i;  // leading padding

    std::uint64_t value = 0;
    bool any_digit = false;
    for (; i < n; ++i) {
        std::uint8_t c = p[i];
        if (c >= '0' && c <= '7') {
            any_digit = true;
            if (value > (std::numeric_limits<std::uint64_t>::max() / 8))
                return NumResult::Overflow;
            value = value * 8 + static_cast<std::uint64_t>(c - '0');
        } else {
            break;
        }
    }
    while (i < n && (p[i] == ' ' || p[i] == '\0')) ++i;  // trailing padding
    if (i != n) return NumResult::Malformed;
    out = any_digit ? value : 0;  // all-NUL / all-space fields mean zero
    return NumResult::Ok;
}

inline NumResult decodeBase256(const std::uint8_t* p, std::size_t n, std::uint64_t& out) {
    if (n == 0) {
        out = 0;
        return NumResult::Ok;
    }
    std::uint64_t value = static_cast<std::uint64_t>(p[0] & 0x7Fu);
    for (std::size_t i = 1; i < n; ++i) {
        if (value > (std::numeric_limits<std::uint64_t>::max() >> 8))
            return NumResult::Overflow;
        value = (value << 8) | static_cast<std::uint64_t>(p[i]);
    }
    out = value;
    return NumResult::Ok;
}

inline NumResult decodeNumber(const std::uint8_t* p, std::size_t n, std::uint64_t& out) {
    if (n > 0 && (p[0] & 0x80u)) return decodeBase256(p, n, out);
    return decodeOctal(p, n, out);
}

// Fixed-width NUL-padded string field: value ends at the first NUL.
inline std::string fieldString(const std::uint8_t* p, std::size_t n) {
    std::size_t len = 0;
    while (len < n && p[len] != '\0') ++len;
    return std::string(reinterpret_cast<const char*>(p), len);
}

// Strict decimal: only ASCII digits, no sign/whitespace, overflow checked.
inline bool parseDecimalStrict(std::string_view text, std::uint64_t& out) {
    if (text.empty()) return false;
    std::uint64_t value = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') return false;
        unsigned digit = static_cast<unsigned>(ch - '0');
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10)
            return false;
        value = value * 10 + digit;
    }
    out = value;
    return true;
}

// Decimal prefix used for PAX timestamps such as "1796921319.303829006".
inline bool parseDecimalPrefix(std::string_view text, std::uint64_t& out) {
    std::size_t digits = 0;
    while (digits < text.size() && text[digits] >= '0' && text[digits] <= '9') ++digits;
    if (digits == 0) return false;
    return parseDecimalStrict(text.substr(0, digits), out);
}

// ---------------------------------------------------------------------------
// PAX record grammar
//
//   <decimal-length> <key>=<value>\n
//
// <length> counts every byte of the record including the length digits, the
// separating space, key, '=', value and the terminating '\n'. `base` is the
// absolute archive offset of data[0].
// ---------------------------------------------------------------------------

inline bool parsePaxRecords(std::string_view data,
                           std::uint64_t base,
                           std::vector<PaxRecord>& records,
                           Error& error) {
    std::size_t pos = 0;
    while (pos < data.size()) {
        const std::size_t record_start = pos;
        const std::uint64_t record_abs = base + record_start;

        std::size_t digit_end = pos;
        while (digit_end < data.size() && data[digit_end] >= '0' && data[digit_end] <= '9')
            ++digit_end;
        if (digit_end == pos) {
            error = {ErrorKind::PaxSyntax, base + pos,
                     "PAX record starts without a decimal length", {}};
            return false;
        }

        std::uint64_t declared = 0;
        if (!parseDecimalStrict(data.substr(pos, digit_end - pos), declared)) {
            error = {ErrorKind::PaxSyntax, record_abs,
                     "PAX record length is not a valid decimal integer", {}};
            return false;
        }

        if (digit_end >= data.size() || data[digit_end] != ' ') {
            error = {ErrorKind::PaxSyntax, base + digit_end,
                     "PAX record length must be followed by a space", {}};
            return false;
        }
        const std::size_t content_begin = digit_end + 1;
        const std::size_t digit_count = digit_end - pos;
        if (declared < static_cast<std::uint64_t>(digit_count + 4)) {
            error = {ErrorKind::PaxSyntax, record_abs,
                     "PAX record length is too small for a key=value record", {}};
            return false;
        }
        if (declared > data.size() - record_start) {
            error = {ErrorKind::PaxSyntax, record_abs,
                     "PAX record length overruns the PAX data block", {}};
            return false;
        }
        const std::size_t record_end = record_start + static_cast<std::size_t>(declared);
        if (data[record_end - 1] != '\n') {
            error = {ErrorKind::PaxSyntax, base + record_end - 1,
                     "PAX record must terminate with a newline", {}};
            return false;
        }
        const std::size_t content_end = record_end - 1;  // excludes '\n'
        for (std::size_t i = content_begin; i < content_end; ++i) {
            if (data[i] == '\n') {
                error = {ErrorKind::PaxSyntax, base + i,
                         "PAX record value contains an embedded newline", {}};
                return false;
            }
        }

        std::size_t equals = std::string_view::npos;
        for (std::size_t i = content_begin; i < content_end; ++i) {
            if (data[i] == '=') {
                equals = i;
                break;
            }
        }
        if (equals == std::string_view::npos || equals == content_begin) {
            error = {ErrorKind::PaxSyntax, base + content_begin,
                     "PAX record requires a non-empty key followed by '='", {}};
            return false;
        }

        PaxRecord record;
        record.key = std::string(data.substr(content_begin, equals - content_begin));
        record.value = std::string(data.substr(equals + 1, content_end - (equals + 1)));
        record.record_offset = record_abs;
        record.value_offset = base + equals + 1;
        record.end_offset = base + record_end;
        records.push_back(std::move(record));

        pos = record_end;
    }
    return true;
}

// Parse the GNU.sparse.map value: comma-separated decimal pairs
// "offset,size[,offset,size...]". Token offsets are absolute archive offsets so
// overlap/range errors can name the exact offending descriptor.
inline bool parseSparseMapString(std::string_view text,
                                 std::uint64_t value_base,
                                 SparseMap& map,
                                 Error& error) {
    struct Token {
        std::string_view text;
        std::uint64_t offset;
    };
    std::vector<Token> tokens;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == ',') {
            tokens.push_back({text.substr(start, i - start), value_base + start});
            start = i + 1;
        }
    }

    if (tokens.size() % 2 != 0) {
        const Token& bad = tokens.back();
        error = {ErrorKind::SparseMap, bad.offset,
                 "GNU.sparse.map must contain an even number of comma-separated integers", {}};
        return false;
    }

    map.value_offset = value_base;
    map.extents.reserve(tokens.size() / 2);
    for (std::size_t i = 0; i < tokens.size(); i += 2) {
        const Token& off_tok = tokens[i];
        const Token& size_tok = tokens[i + 1];

        std::uint64_t offset = 0;
        std::uint64_t size = 0;
        if (!parseDecimalStrict(off_tok.text, offset)) {
            std::uint64_t bad_at = off_tok.offset;
            for (std::size_t k = 0; k < off_tok.text.size(); ++k) {
                char ch = off_tok.text[k];
                if (ch < '0' || ch > '9') {
                    bad_at = off_tok.offset + k;
                    break;
                }
            }
            error = {ErrorKind::SparseMap, bad_at,
                     "GNU.sparse.map offset is not a non-negative decimal integer", {}};
            return false;
        }
        if (!parseDecimalStrict(size_tok.text, size)) {
            std::uint64_t bad_at = size_tok.offset;
            for (std::size_t k = 0; k < size_tok.text.size(); ++k) {
                char ch = size_tok.text[k];
                if (ch < '0' || ch > '9') {
                    bad_at = size_tok.offset + k;
                    break;
                }
            }
            error = {ErrorKind::SparseMap, bad_at,
                     "GNU.sparse.map size is not a non-negative decimal integer", {}};
            return false;
        }
        if (size != 0 && offset > std::numeric_limits<std::uint64_t>::max() - size) {
            error = {ErrorKind::SparseRange, off_tok.offset,
                     "GNU.sparse.map extent offset+size overflows uint64", {}};
            return false;
        }
        map.extents.push_back(
            {offset, size, off_tok.offset, size_tok.offset});
    }
    map.valid = true;
    return true;
}

// Validate a parsed map: explicit logical size bounds and pairwise overlap.
inline bool validateSparseMap(SparseMap& map,
                             std::uint64_t stored_payload_size,
                             Error& error) {
    std::uint64_t map_end = 0;
    std::uint64_t chunk_total = 0;
    for (const SparseExtent& extent : map.extents) {
        std::uint64_t end = extent.offset + extent.size;  // overflow ruled out at parse
        map_end = std::max(map_end, end);
        chunk_total += extent.size;  // sizes bounded by uint64; sum checked below
        if (chunk_total < extent.size) {
            error = {ErrorKind::SparseRange, map.value_offset,
                     "GNU.sparse.map total chunk size overflows uint64", {}};
            return false;
        }
        if (map.logical_size != 0 && end > map.logical_size) {
            error = {ErrorKind::SparseRange, extent.offset_token_offset,
                     "sparse extent lies beyond GNU.sparse.realsize/size", {}};
            return false;
        }
    }
    if (map.logical_size == 0) map.logical_size = map_end;

    if (chunk_total > stored_payload_size) {
        error = {ErrorKind::SparseRange, map.value_offset,
                 "sparse chunk bytes exceed the entry's declared payload size", {}};
        return false;
    }

    std::vector<std::size_t> order(map.extents.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (map.extents[a].offset != map.extents[b].offset)
            return map.extents[a].offset < map.extents[b].offset;
        return a < b;
    });

    for (std::size_t k = 1; k < order.size(); ++k) {
        const SparseExtent& previous = map.extents[order[k - 1]];
        const SparseExtent& current = map.extents[order[k]];
        std::uint64_t previous_end = previous.offset + previous.size;
        if (current.offset < previous_end) {
            error = {ErrorKind::SparseOverlap, current.offset_token_offset,
                     "sparse map extents overlap", {}};
            return false;
        }
    }
    return true;
}

}  // namespace detail

// ---------------------------------------------------------------------------
// Public data model
// ---------------------------------------------------------------------------

struct EntryInfo {
    std::string name;
    std::string linkname;
    std::string uname;
    std::string gname;
    std::string magic;
    unsigned typeflag = 0;                     // raw tar typeflag byte
    std::uint32_t mode = 0;
    std::uint64_t uid = 0;
    std::uint64_t gid = 0;
    std::uint64_t size = 0;                    // on-disk payload length (PAX size overrides)
    std::uint64_t mtime = 0;
    std::uint64_t atime = 0;
    std::uint64_t ctime = 0;
    std::uint64_t devmajor = 0;
    std::uint64_t devminor = 0;

    bool pax_applied = false;
    bool gnu_long_name = false;
    bool gnu_long_link = false;
    bool sparse = false;
    SparseMap sparse_map;
    PathSafety safety;

    std::uint64_t header_offset = 0;            // absolute offset of the 512 header
    std::uint64_t data_offset = 0;            // absolute offset of the first payload byte

    // Valid only while the Parser is emitting this entry's callbacks; copy if
    // the handler needs to retain the tables.
    const std::vector<PaxRecord>* pax_global = nullptr;
    const std::vector<PaxRecord>* pax_local = nullptr;
};

struct DataSlice {
    std::uint64_t logical_offset = 0;  // file offset for normal entries; map offset for sparse
    std::span<const std::uint8_t> bytes;
};

class Handler {
public:
    virtual ~Handler() = default;

    // Called after the header and all applicable PAX/GNU metadata have been
    // resolved, before any payload slice of the entry is delivered.
    virtual void on_entry(const EntryInfo& /*entry*/) {}

    // Synchronous payload slice. The span references the caller's feed buffer
    // and is invalid once feed() returns. For sparse entries slices follow the
    // validated map extents in archive order; gaps are zero holes described by
    // EntryInfo::sparse_map.
    virtual void on_data(const DataSlice& /*slice*/) {}

    // Called after the complete declared payload and block framing were consumed.
    virtual void on_entry_end(const EntryInfo& /*entry*/) {}

    // Called after the two consecutive zero 512-byte end-of-archive blocks.
    virtual void on_end() {}
};

// ---------------------------------------------------------------------------
// Streaming parser
// ---------------------------------------------------------------------------

class Parser {
public:
    explicit Parser(Handler& handler, Options options = {})
        : handler_(handler), options_(std::move(options)) {}

    Parser(const Parser&) = delete;
    Parser& operator=(const Parser&) = delete;

    // Feed an arbitrary byte range. Chunk boundaries are irrelevant; the parser
    // keeps only the 512-byte header assembly state and small per-entry state.
    // Returns false once the first violation was recorded; later feeds are no-ops.
    bool feed(const void* data, std::size_t length) {
        fed_total_ += length;
        if (failed_ || state_ == State::Done) return !failed_;
        if (length == 0) return true;

        const auto* cursor = static_cast<const std::uint8_t*>(data);
        std::size_t available = length;

        while (available > 0 && !failed_ && state_ != State::Done) {
            switch (state_) {
            case State::Header: {
                if (hdr_fill_ == 0) {
                    hdr_start_ = pos_;
                    sum_unsigned_ = 0;
                    sum_signed_ = 0;
                }
                std::size_t need = BLOCK_SIZE - hdr_fill_;
                std::size_t take = std::min(available, need);
                std::memcpy(header_ + hdr_fill_, cursor, take);
                for (std::size_t i = 0; i < take; ++i) {
                    std::size_t index = hdr_fill_ + i;
                    if (index < CHECKSUM_OFFSET || index >= CHECKSUM_OFFSET + CHECKSUM_LENGTH) {
                        std::uint8_t byte = cursor[i];
                        sum_unsigned_ += byte;
                        sum_signed_ += static_cast<std::int64_t>(static_cast<std::int8_t>(byte));
                    }
                }
                hdr_fill_ += take;
                pos_ += take;
                cursor += take;
                available -= take;
                if (hdr_fill_ == BLOCK_SIZE) {
                    hdr_fill_ = 0;
                    processHeaderBlock();
                }
                break;
            }
            case State::Payload: {
                std::uint64_t remaining = payload_total_ - payload_done_;
                std::size_t take = static_cast<std::size_t>(
                    std::min<std::uint64_t>(available, remaining));
                if (meta_mode_ != MetaKind::None) {
                    meta_buffer_.append(reinterpret_cast<const char*>(cursor), take);
                } else if (entry_.sparse) {
                    deliverSparseBytes(cursor, take);
                } else {
                    DataSlice slice{payload_done_,
                                    std::span<const std::uint8_t>(cursor, take)};
                    handler_.on_data(slice);
                }
                payload_done_ += take;
                pos_ += take;
                cursor += take;
                available -= take;
                if (payload_done_ == payload_total_) completePayload();
                break;
            }
            case State::Padding: {
                std::size_t take = static_cast<std::size_t>(
                    std::min<std::uint64_t>(available, padding_remaining_));
                padding_remaining_ -= take;
                pos_ += take;
                cursor += take;
                available -= take;
                if (padding_remaining_ == 0) state_ = State::Header;
                break;
            }
            case State::Done:
            case State::Error:
                break;
            }
        }
        return !failed_;
    }

    bool feed(std::span<const std::uint8_t> data) {
        return feed(data.data(), data.size());
    }

    // Signal end of input. Returns false if the stream is truncated or a prior
    // violation was recorded.
    bool finish() {
        if (failed_) return false;
        if (state_ == State::Done) return true;

        switch (state_) {
        case State::Header:
            if (eof_zero_seen_) {
                fail(ErrorKind::Truncated, hdr_start_,
                     "archive truncated after a single zero block: the second "
                     "end-of-archive zero block is missing");
            } else if (hdr_fill_ > 0) {
                fail(ErrorKind::Truncated, hdr_start_,
                     "archive truncated inside a 512-byte header block");
            } else {
                fail(ErrorKind::Truncated, pos_,
                     "archive truncated before the two end-of-archive zero blocks");
            }
            break;
        case State::Payload:
            fail(ErrorKind::Truncated, pos_,
                 "archive truncated inside an entry payload");
            break;
        case State::Padding:
            fail(ErrorKind::Truncated, pos_,
                 "archive truncated inside 512-byte block padding");
            break;
        case State::Done:
            return true;
        case State::Error:
            return false;
        }
        return false;
    }

    bool ok() const { return !failed_; }
    const Error& last_error() const { return error_; }
    std::uint64_t bytes_fed() const { return fed_total_; }
    std::uint64_t bytes_processed() const { return pos_; }

    const std::vector<PaxRecord>& globalPaxRecords() const { return global_records_; }
    const std::vector<PaxRecord>& localPaxRecords() const { return local_records_; }

private:
    enum class State { Header, Payload, Padding, Done, Error };
    enum class MetaKind { None, PaxLocal, PaxGlobal, LongName, LongLink };

    Handler& handler_;
    Options options_;

    State state_ = State::Header;
    Error error_;
    bool failed_ = false;

    std::uint64_t fed_total_ = 0;
    std::uint64_t pos_ = 0;                 // absolute offset of next unprocessed byte

    std::uint8_t header_[BLOCK_SIZE]{};
    std::size_t hdr_fill_ = 0;
    std::uint64_t hdr_start_ = 0;
    std::uint64_t sum_unsigned_ = 0;
    std::int64_t sum_signed_ = 0;

    bool eof_zero_seen_ = false;
    std::uint64_t eof_zero_start_ = 0;

    // Current entry / metadata framing.
    EntryInfo entry_;
    MetaKind meta_mode_ = MetaKind::None;
    std::string meta_buffer_;
    std::uint64_t meta_base_ = 0;
    std::uint64_t payload_total_ = 0;
    std::uint64_t payload_done_ = 0;
    std::uint64_t padding_remaining_ = 0;

    // Sparse delivery cursor.
    std::size_t sparse_index_ = 0;
    std::uint64_t sparse_extent_done_ = 0;

    // PAX lifecycle: global table survives entries; local table is consumed by
    // the immediately following real entry and then cleared.
    std::vector<PaxRecord> global_records_;
    std::vector<PaxRecord> local_records_;
    std::string gnu_long_name_;
    std::string gnu_long_link_;

    struct SparseBuild {
        bool has_map = false;
        std::string map_text;
        std::uint64_t map_value_offset = 0;
        bool has_logical_size = false;
        std::uint64_t logical_size = 0;
        const PaxRecord* pending_offset = nullptr;
        std::vector<std::pair<const PaxRecord*, const PaxRecord*>> ordered_pairs;
    } sparse_build_;

    void fail(ErrorKind kind, std::uint64_t offset, std::string message) {
        if (failed_) return;
        failed_ = true;
        state_ = State::Error;
        error_ = Error{kind, offset, std::move(message), entry_.name};
    }

    void fail(const Error& error) {
        if (failed_) return;
        failed_ = true;
        state_ = State::Error;
        error_ = error;
        if (error_.entry_name.empty()) error_.entry_name = entry_.name;
    }

    void releaseMetaBuffer() {
        std::string empty;
        meta_buffer_.swap(empty);
    }

    void processHeaderBlock() {
        const std::uint8_t* header = header_;

        if (detail::isZeroBlock(header)) {
            if (!eof_zero_seen_) {
                eof_zero_seen_ = true;
                eof_zero_start_ = hdr_start_;
                // The next block is the mandatory second zero block.
                hdr_start_ += BLOCK_SIZE;
                state_ = State::Header;
                return;
            }
            state_ = State::Done;
            handler_.on_end();
            return;
        }

        if (eof_zero_seen_) {
            fail(ErrorKind::InvalidBlockSequence, hdr_start_,
                 "non-zero header block follows the first end-of-archive zero block");
            return;
        }

        // --- Checksum (both unsigned-byte and signed-char conventions) -----
        std::uint64_t stored_checksum = 0;
        if (detail::decodeOctal(header + CHECKSUM_OFFSET, CHECKSUM_LENGTH, stored_checksum)
            != detail::NumResult::Ok) {
            fail(ErrorKind::InvalidChecksum, hdr_start_,
                 "checksum field is not a valid octal number");
            return;
        }
        const std::uint64_t unsigned_sum = sum_unsigned_ + CHECKSUM_LENGTH * 0x20u;
        const std::int64_t signed_sum = sum_signed_ + CHECKSUM_LENGTH * 0x20;
        const bool unsigned_match = stored_checksum == unsigned_sum;
        const bool signed_match = signed_sum >= 0 &&
                                  stored_checksum == static_cast<std::uint64_t>(signed_sum);
        if (!unsigned_match && !signed_match) {
            fail(ErrorKind::InvalidChecksum, hdr_start_,
                 "header checksum mismatch (tried unsigned and signed octal sums)");
            return;
        }

        // --- Fixed numeric fields ------------------------------------------
        std::uint64_t mode = 0, uid = 0, gid = 0, size = 0;
        std::uint64_t mtime = 0, devmajor = 0, devminor = 0;
        auto number = [&](std::size_t offset, std::size_t length, std::uint64_t& value) -> bool {
            detail::NumResult result = detail::decodeNumber(header + offset, length, value);
            if (result == detail::NumResult::Ok) return true;
            if (result == detail::NumResult::Overflow) {
                fail(ErrorKind::IntegerOverflow, hdr_start_,
                     "numeric header field exceeds uint64 range");
            } else {
                fail(ErrorKind::InvalidOctal, hdr_start_,
                     "numeric header field is not valid octal/Base-256 encoding");
            }
            return false;
        };
        if (!number(100, 8, mode) || !number(108, 8, uid) || !number(116, 8, gid) ||
            !number(124, 12, size) || !number(136, 12, mtime) ||
            !number(329, 8, devmajor) || !number(337, 8, devminor)) {
            return;
        }

        const unsigned typeflag = header[156];
        const std::string name = detail::fieldString(header, 100);
        const std::string prefix = detail::fieldString(header + 345, 155);
        std::string full_name = name;
        if (!prefix.empty()) {
            full_name = name.empty() ? prefix : prefix + "/" + name;
        }
        const std::string linkname = detail::fieldString(header + 157, 100);

        switch (static_cast<char>(typeflag)) {
        case 'x':
            beginMetaEntry(MetaKind::PaxLocal, size);
            return;
        case 'g':
            beginMetaEntry(MetaKind::PaxGlobal, size);
            return;
        case 'L':
            beginMetaEntry(MetaKind::LongName, size);
            return;
        case 'K':
            beginMetaEntry(MetaKind::LongLink, size);
            return;
        default:
            buildRealEntry(header, typeflag, full_name, linkname, mode, uid, gid,
                           size, mtime, devmajor, devminor);
            return;
        }
    }

    void beginMetaEntry(MetaKind kind, std::uint64_t declared_size) {
        meta_mode_ = kind;
        meta_buffer_.clear();
        meta_base_ = hdr_start_ + BLOCK_SIZE;
        payload_total_ = declared_size;
        payload_done_ = 0;
        state_ = State::Payload;
    }

    void applyPaxKey(const PaxRecord& record, EntryInfo& entry) {
        const std::string& key = record.key;
        const std::string& value = record.value;

        if (key == "path") {
            entry.name = value;
        } else if (key == "linkpath") {
            entry.linkname = value;
        } else if (key == "size") {
            std::uint64_t parsed = 0;
            if (!detail::parseDecimalStrict(value, parsed)) {
                fail(ErrorKind::PaxValue, record.value_offset,
                     "PAX 'size' is not a valid decimal uint64");
                return;
            }
            entry.size = parsed;
        } else if (key == "uid") {
            std::uint64_t parsed = 0;
            if (!detail::parseDecimalStrict(value, parsed)) {
                fail(ErrorKind::PaxValue, record.value_offset,
                     "PAX 'uid' is not a valid decimal uint64");
                return;
            }
            entry.uid = parsed;
        } else if (key == "gid") {
            std::uint64_t parsed = 0;
            if (!detail::parseDecimalStrict(value, parsed)) {
                fail(ErrorKind::PaxValue, record.value_offset,
                     "PAX 'gid' is not a valid decimal uint64");
                return;
            }
            entry.gid = parsed;
        } else if (key == "mode") {
            std::uint64_t parsed = 0;
            if (detail::parseDecimalStrict(value, parsed)) entry.mode = static_cast<std::uint32_t>(parsed);
        } else if (key == "uname") {
            entry.uname = value;
        } else if (key == "gname") {
            entry.gname = value;
        } else if (key == "mtime") {
            std::uint64_t parsed = 0;
            if (detail::parseDecimalPrefix(value, parsed)) entry.mtime = parsed;
        } else if (key == "atime") {
            std::uint64_t parsed = 0;
            if (detail::parseDecimalPrefix(value, parsed)) entry.atime = parsed;
        } else if (key == "ctime") {
            std::uint64_t parsed = 0;
            if (detail::parseDecimalPrefix(value, parsed)) entry.ctime = parsed;
        } else if (key == "GNU.sparse.map") {
            sparse_build_.has_map = true;
            sparse_build_.map_text = value;
            sparse_build_.map_value_offset = record.value_offset;
        } else if (key == "GNU.sparse.realsize" || key == "GNU.sparse.size") {
            std::uint64_t parsed = 0;
            if (detail::parseDecimalStrict(value, parsed)) {
                sparse_build_.has_logical_size = true;
                sparse_build_.logical_size = parsed;
            }
        } else if (key == "GNU.sparse.offset") {
            sparse_build_.pending_offset = &record;
        } else if (key == "GNU.sparse.numbytes") {
            if (sparse_build_.pending_offset != nullptr) {
                sparse_build_.ordered_pairs.emplace_back(sparse_build_.pending_offset, &record);
                sparse_build_.pending_offset = nullptr;
            } else {
                fail(ErrorKind::SparseMap, record.value_offset,
                     "GNU.sparse.numbytes without a preceding GNU.sparse.offset");
            }
        }
        // Unknown / vendor keys are retained in the PAX tables exposed via
        // EntryInfo::pax_global / pax_local.
    }

    bool finalizeSparse(EntryInfo& entry) {
        SparseBuild& build = sparse_build_;
        const bool map_from_key = build.has_map;
        const bool map_from_pairs = !build.ordered_pairs.empty();
        const bool legacy_sparse_type = entry.typeflag == static_cast<unsigned>('S');

        if (!map_from_key && !map_from_pairs) {
            if (legacy_sparse_type) {
                // Legacy in-header / in-data GNU sparse descriptors are not
                // part of the GNU.sparse.map PAX contract; deliver the declared
                // payload as ordinary slices.
                entry.sparse = false;
            }
            return true;
        }

        entry.sparse = true;
        SparseMap& map = entry.sparse_map;
        if (map_from_key) {
            Error map_error;
            if (!detail::parseSparseMapString(build.map_text, build.map_value_offset,
                                              map, map_error)) {
                fail(map_error);
                return false;
            }
        } else {
            map.value_offset = build.ordered_pairs.front().first->value_offset;
            for (const auto& pair : build.ordered_pairs) {
                std::uint64_t offset = 0;
                std::uint64_t size = 0;
                if (!detail::parseDecimalStrict(pair.first->value, offset)) {
                    fail(ErrorKind::SparseMap, pair.first->value_offset,
                         "GNU.sparse.offset is not a decimal integer");
                    return false;
                }
                if (!detail::parseDecimalStrict(pair.second->value, size)) {
                    fail(ErrorKind::SparseMap, pair.second->value_offset,
                         "GNU.sparse.numbytes is not a decimal integer");
                    return false;
                }
                if (size != 0 && offset > std::numeric_limits<std::uint64_t>::max() - size) {
                    fail(ErrorKind::SparseRange, pair.first->value_offset,
                         "sparse extent offset+size overflows uint64");
                    return false;
                }
                map.extents.push_back(
                    {offset, size, pair.first->value_offset, pair.second->value_offset});
            }
            map.valid = true;
        }

        if (build.has_logical_size) map.logical_size = build.logical_size;
        Error validation_error;
        if (!detail::validateSparseMap(map, entry.size, validation_error)) {
            fail(validation_error);
            return false;
        }
        return true;
    }

    void buildRealEntry(const std::uint8_t* header,
                        unsigned typeflag,
                        std::string name,
                        std::string linkname,
                        std::uint64_t mode,
                        std::uint64_t uid,
                        std::uint64_t gid,
                        std::uint64_t size,
                        std::uint64_t mtime,
                        std::uint64_t devmajor,
                        std::uint64_t devminor) {
        entry_ = EntryInfo{};
        sparse_build_ = SparseBuild{};

        entry_.name = std::move(name);
        entry_.linkname = std::move(linkname);
        entry_.uname = detail::fieldString(header + 265, 32);
        entry_.gname = detail::fieldString(header + 297, 32);
        entry_.magic = detail::fieldString(header + 257, 6);
        entry_.typeflag = typeflag;
        entry_.mode = static_cast<std::uint32_t>(mode);
        entry_.uid = uid;
        entry_.gid = gid;
        entry_.size = size;
        entry_.mtime = mtime;
        entry_.devmajor = devmajor;
        entry_.devminor = devminor;
        entry_.header_offset = hdr_start_;
        entry_.data_offset = hdr_start_ + BLOCK_SIZE;
        entry_.pax_global = &global_records_;
        entry_.pax_local = &local_records_;

        if (!gnu_long_name_.empty()) {
            entry_.name = gnu_long_name_;
            entry_.gnu_long_name = true;
        }
        if (!gnu_long_link_.empty()) {
            entry_.linkname = gnu_long_link_;
            entry_.gnu_long_link = true;
        }

        for (const PaxRecord& record : global_records_) {
            applyPaxKey(record, entry_);
            if (failed_) return;
        }
        for (const PaxRecord& record : local_records_) {
            applyPaxKey(record, entry_);
            if (failed_) return;
        }
        entry_.pax_applied = !global_records_.empty() || !local_records_.empty();

        if (!finalizeSparse(entry_)) return;

        entry_.safety = detail::analyzePath(entry_.name, entry_.linkname);
        const SecurityPolicy& policy = options_.security;
        if (policy.reject_absolute_name && entry_.safety.name_absolute) {
            fail(ErrorKind::UnsafePath, entry_.header_offset,
                 "absolute entry path rejected by security policy");
            return;
        }
        if (policy.reject_parent_name && entry_.safety.name_has_parent) {
            fail(ErrorKind::UnsafePath, entry_.header_offset,
                 "entry path contains a '..' component rejected by security policy");
            return;
        }
        if (policy.reject_absolute_link && entry_.safety.link_absolute) {
            fail(ErrorKind::UnsafePath, entry_.header_offset,
                 "absolute symlink/hardlink target rejected by security policy");
            return;
        }
        if (policy.reject_parent_link && entry_.safety.link_has_parent) {
            fail(ErrorKind::UnsafePath, entry_.header_offset,
                 "link target contains a '..' component rejected by security policy");
            return;
        }
        if (policy.reject_escaping_link && entry_.safety.link_escapes_root) {
            fail(ErrorKind::UnsafePath, entry_.header_offset,
                 "link target lexically escapes the archive root");
            return;
        }
        if (policy.reject_symlink && typeflag == static_cast<unsigned>('2')) {
            fail(ErrorKind::UnsafePath, entry_.header_offset,
                 "symlink entries rejected by security policy");
            return;
        }

        sparse_index_ = 0;
        sparse_extent_done_ = 0;
        payload_total_ = entry_.size;
        payload_done_ = 0;
        meta_mode_ = MetaKind::None;
        state_ = State::Payload;
        handler_.on_entry(entry_);
    }

    void deliverSparseBytes(const std::uint8_t* cursor, std::size_t length) {
        std::size_t consumed = 0;
        while (consumed < length) {
            while (sparse_index_ < entry_.sparse_map.extents.size() &&
                   entry_.sparse_map.extents[sparse_index_].size == 0) {
                ++sparse_index_;
                sparse_extent_done_ = 0;
            }
            if (sparse_index_ >= entry_.sparse_map.extents.size()) return;  // unreferenced padding

            const SparseExtent& extent = entry_.sparse_map.extents[sparse_index_];
            std::uint64_t available = extent.size - sparse_extent_done_;
            std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(length - consumed,
                                                                                 available));
            DataSlice slice{extent.offset + sparse_extent_done_,
                            std::span<const std::uint8_t>(cursor + consumed, take)};
            handler_.on_data(slice);
            consumed += take;
            sparse_extent_done_ += take;
            if (sparse_extent_done_ == extent.size) {
                ++sparse_index_;
                sparse_extent_done_ = 0;
            }
        }
    }

    void completePayload() {
        if (meta_mode_ == MetaKind::PaxLocal || meta_mode_ == MetaKind::PaxGlobal) {
            std::vector<PaxRecord> parsed;
            Error parse_error;
            std::string_view data(meta_buffer_.data(), meta_buffer_.size());
            if (!detail::parsePaxRecords(data, meta_base_, parsed, parse_error)) {
                fail(parse_error);
                return;
            }
            if (meta_mode_ == MetaKind::PaxLocal) {
                local_records_.insert(local_records_.end(),
                                      std::make_move_iterator(parsed.begin()),
                                      std::make_move_iterator(parsed.end()));
            } else {
                global_records_.insert(global_records_.end(),
                                       std::make_move_iterator(parsed.begin()),
                                       std::make_move_iterator(parsed.end()));
            }
            releaseMetaBuffer();
            meta_mode_ = MetaKind::None;
        } else if (meta_mode_ == MetaKind::LongName) {
            gnu_long_name_ = detail::fieldString(
                reinterpret_cast<const std::uint8_t*>(meta_buffer_.data()), meta_buffer_.size());
            releaseMetaBuffer();
            meta_mode_ = MetaKind::None;
        } else if (meta_mode_ == MetaKind::LongLink) {
            gnu_long_link_ = detail::fieldString(
                reinterpret_cast<const std::uint8_t*>(meta_buffer_.data()), meta_buffer_.size());
            releaseMetaBuffer();
            meta_mode_ = MetaKind::None;
        } else {
            handler_.on_entry_end(entry_);
            // Local PAX and GNU long-name/link pending state is one-shot.
            local_records_.clear();
            gnu_long_name_.clear();
            gnu_long_link_.clear();
        }

        padding_remaining_ = (BLOCK_SIZE - (payload_total_ % BLOCK_SIZE)) % BLOCK_SIZE;
        state_ = State::Padding;
    }
};

}  // namespace tarstream
