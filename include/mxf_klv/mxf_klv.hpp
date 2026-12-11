#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace mxf_klv {

using Byte = std::uint8_t;
using Key = std::array<Byte, 16>;

inline constexpr std::size_t kKeySize = 16;
inline constexpr std::size_t kLocalTagSize = 2;
inline constexpr std::size_t kMaxBerLengthBytes = 8;
inline constexpr std::size_t kDefaultPayloadBlockSize = 64U * 1024U;
inline constexpr std::size_t kMaxPayloadBlockSize = 1024U * 1024U;

enum class ItemClass : std::uint8_t {
    Unknown,
    PartitionPack,
    PrimerPack,
    LocalSet,
    FillItem,
    RandomIndexPack,
    EssenceElement,
    SystemMetadataPack,
    EncryptedTriplet,
};

enum class PartitionKind : std::uint8_t {
    Unknown,
    Header,
    Body,
    Footer,
    GenericStreamBody,
};

enum class PartitionStatus : std::uint8_t {
    Unknown = 0,
    OpenIncomplete = 0x01,
    ClosedIncomplete = 0x02,
    OpenComplete = 0x03,
    ClosedComplete = 0x04,
    GenericStream = 0x11,
};

enum class LengthForm : std::uint8_t {
    Short,
    Long,
    Indefinite,
};

enum class ErrorCode : std::uint16_t {
    None = 0,
    IllegalKeyPrefix,
    LengthByteOutOfRange,
    TruncatedKey,
    TruncatedLength,
    TruncatedValue,
    LocalSetLengthMismatch,
    UnclosedIndefiniteBlock,
    TruncatedStream,
};

struct ErrorInfo {
    ErrorCode code = ErrorCode::None;

    // Absolute offset of the malformed construct's first relevant byte.
    std::uint64_t offset = 0;

    // Additional boundary: EOF, expected end, or recovery header offset.
    std::uint64_t detail_offset = 0;

    std::string message;
};

struct Event {
    enum class Type : std::uint8_t {
        StreamStart,
        StreamEnd,
        ItemStart,
        ItemEnd,
        PayloadChunk,
        LocalTagStart,
        LocalTagEnd,
        LocalValueChunk,
        Error,
        Recovery,
    };

    Type type = Type::StreamStart;

    // Primary stream offset for this event.
    std::uint64_t offset = 0;

    // Exclusive end offset where meaningful.
    std::uint64_t end_offset = 0;

    // Declared KLV/local value length. For StreamEnd this is total bytes fed.
    std::uint64_t length = 0;

    // Absolute offset of the current value's first byte.
    std::uint64_t value_offset = 0;

    // Canonical chunk sequence inside the current value.
    std::uint64_t chunk_index = 0;

    Key key{};
    ItemClass item = ItemClass::Unknown;
    PartitionKind partition = PartitionKind::Unknown;
    PartitionStatus partition_status = PartitionStatus::Unknown;
    LengthForm length_form = LengthForm::Short;
    std::uint8_t length_field_size = 0;

    std::uint16_t local_tag = 0;
    std::uint64_t tag_offset = 0;

    ErrorInfo error;

    // Valid only during the listener callback.
    std::span<const Byte> data;
};

class EventListener {
public:
    virtual ~EventListener();

    virtual void on_event(const Event& event) = 0;
};

struct Config {
    // Canonical payload event size. Feed fragmentation never changes event
    // boundaries; only this configured block size and logical offsets do.
    std::size_t payload_block_size = kDefaultPayloadBlockSize;

    // Decode tag/length/value pairs inside known MXF local-set packs.
    bool parse_local_sets = true;

    // Scan forward to the next legal partition key after a framing error.
    bool recover_at_partition = true;

    // Attempt local-tag decoding for every KLV value, including unknown keys.
    bool parse_all_local_sets = false;

    // BER long-form continuation byte limit. ST 379/336-compatible streams
    // use at most eight length bytes.
    std::uint8_t max_long_length_bytes = kMaxBerLengthBytes;

    // Additional 16-byte keys whose values are decoded as local tag sets.
    std::vector<Key> local_set_keys;
};

struct KeyClassification {
    ItemClass item = ItemClass::Unknown;
    PartitionKind partition = PartitionKind::Unknown;
    PartitionStatus partition_status = PartitionStatus::Unknown;
};

class Parser {
public:
    Parser(EventListener& listener, Config config = {});
    ~Parser();

    Parser(const Parser&) = delete;
    Parser& operator=(const Parser&) = delete;

    // Feed any number of bytes. Empty spans are accepted and ignored.
    void feed(std::span<const Byte> data);

    // Mark end of stream and report truncation/unclosed indefinite blocks.
    void finish();

    // Return to initial state. The attached listener remains unchanged.
    void reset();

    std::uint64_t bytes_fed() const noexcept;
    std::uint64_t item_count() const noexcept;
    std::uint64_t error_count() const noexcept;
    bool has_error() const noexcept;
    const ErrorInfo& last_error() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

Key make_key(std::initializer_list<Byte> bytes);
Key partition_pack_key(PartitionKind kind,
                       PartitionStatus status = PartitionStatus::ClosedComplete);
KeyClassification classify_key(const Key& key);
bool is_partition_pack_key(const Key& key);
const char* item_class_name(ItemClass item) noexcept;
const char* partition_kind_name(PartitionKind kind) noexcept;
const char* partition_status_name(PartitionStatus status) noexcept;
const char* error_code_name(ErrorCode code) noexcept;
std::string key_to_hex(const Key& key);

// Stream a file through Parser using bounded stack/heap read buffers.
std::error_code decode_file(const std::filesystem::path& path,
                            EventListener& listener,
                            const Config& config = {});

} // namespace mxf_klv
