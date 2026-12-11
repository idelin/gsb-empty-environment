#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bufr {

enum class ErrorCode : std::uint32_t {
    None = 0,
    EmptyStream,
    TruncatedStream,
    BadMagic,
    UnsupportedEdition,
    InvalidSectionLength,
    LengthMismatch,
    UndefinedDescriptor,
    InvalidDescriptor,
    UnsupportedOperator,
    InvalidOperator,
    InvalidReplicationCount,
    TruncatedData,
    BadTailMarker,
    CompressedReplicationMismatch,
    TemplateLimitExceeded,
    MessageTooLarge,
    InternalError
};

const char* error_code_name(ErrorCode code) noexcept;

struct DecodeError {
    ErrorCode code = ErrorCode::None;
    std::uint64_t offset = 0;
    std::uint64_t expected_offset = 0;
    std::string message;
};

struct Identification {
    std::uint8_t master_table = 0;
    std::uint16_t centre = 0;
    std::uint16_t subcentre = 0;
    std::uint8_t update_sequence = 0;
    std::uint8_t optional_section_flag = 0;
    std::uint8_t data_category = 0;
    std::uint8_t data_subcategory = 0;
    std::uint8_t local_data_subcategory = 0;
    std::uint8_t master_table_version = 0;
    std::uint8_t local_table_version = 0;
    std::uint16_t year = 0;
    std::uint8_t month = 0;
    std::uint8_t day = 0;
    std::uint8_t hour = 0;
    std::uint8_t minute = 0;
    std::uint8_t second = 0;
    std::vector<std::uint8_t> trailing_bytes;
};

struct SectionInfo {
    std::uint8_t number = 0;
    std::uint64_t offset = 0;
    std::uint32_t length = 0;
};

struct DescriptorInfo {
    std::uint32_t code = 0;
    std::uint16_t wire = 0;
    std::uint64_t offset = 0;
    std::uint8_t f = 0;
    std::uint8_t x = 0;
    std::uint8_t y = 0;
};

struct MessageInfo {
    std::uint64_t marker_offset = 0;
    std::uint32_t edition = 4;
    std::uint32_t total_length = 0;
    std::uint16_t subset_count = 0;
    std::uint8_t flags = 0;
    bool observed = false;
    bool compressed = false;
    Identification identification;
    std::vector<SectionInfo> sections;
    std::vector<DescriptorInfo> root_descriptors;
};

struct Field {
    std::uint32_t subset = 0;
    std::uint32_t occurrence = 0;
    std::uint32_t descriptor = 0;
    std::string_view name;
    std::string_view unit;
    std::int32_t scale = 0;
    std::int64_t reference = 0;
    std::uint32_t width_bits = 0;
    std::uint64_t raw = 0;
    double value = 0.0;
    bool missing = false;
    bool compressed = false;
    std::uint64_t bit_offset = 0;
};

struct Subset {
    std::uint32_t index = 0;
    std::vector<Field> fields;
};

struct Message {
    MessageInfo info;
    std::vector<Subset> subsets;
    bool zero_subsets = false;
};

struct TableBEntry {
    std::uint32_t code = 0;
    std::string name;
    std::string unit;
    std::int32_t scale = 0;
    std::int64_t reference = 0;
    std::uint32_t width_bits = 0;
};

class TableRegistry {
public:
    TableRegistry();

    void add_table_b(TableBEntry entry);
    void add_table_d(std::uint32_t code, std::vector<std::uint32_t> children);
    void add_builtin_tables();

    const TableBEntry* find_table_b(std::uint32_t code) const noexcept;
    const std::vector<std::uint32_t>* find_table_d(std::uint32_t code) const noexcept;

private:
    std::unordered_map<std::uint32_t, TableBEntry> table_b_;
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> table_d_;
};

class EventSink {
public:
    virtual ~EventSink();

    virtual void message_start(const MessageInfo& info);
    virtual void field(const Field& field);
    virtual void message_end(const MessageInfo& info);
    virtual void error(const DecodeError& error, std::uint64_t recovery_offset);
};

class CollectingSink final : public EventSink {
public:
    void message_start(const MessageInfo& info) override;
    void field(const Field& field) override;
    void message_end(const MessageInfo& info) override;
    void error(const DecodeError& error, std::uint64_t recovery_offset) override;

    std::vector<Message> messages;
    std::vector<DecodeError> errors;
    std::deque<std::string> string_pool;

private:
    Message current_message_;
    bool message_active_ = false;
};

struct DecodeOptions {
    std::uint32_t max_template_nodes = 200000;
    std::uint64_t max_message_bytes = 64ULL * 1024ULL * 1024ULL;
    bool strict_unknown_operators = true;
};

struct StreamReport {
    enum class Status { Ok, Empty, ZeroSubsets, Truncated, Failed };

    std::uint64_t bytes_fed = 0;
    std::uint64_t messages = 0;
    std::uint64_t zero_subset_messages = 0;
    std::uint64_t error_count = 0;
    Status status = Status::Ok;
    std::vector<DecodeError> errors;
};

class StreamDecoder {
public:
    StreamDecoder(TableRegistry& tables, EventSink& sink, DecodeOptions options = {});
    ~StreamDecoder();

    StreamDecoder(const StreamDecoder&) = delete;
    StreamDecoder& operator=(const StreamDecoder&) = delete;

    void feed(std::span<const std::byte> chunk);
    StreamReport finish();
    const StreamReport& report() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct DecodeResult {
    StreamReport report;
    std::vector<Message> messages;
    std::vector<DecodeError> errors;
    std::deque<std::string> string_pool;
};

DecodeResult decode_all(std::span<const std::byte> data,
                        TableRegistry& tables,
                        DecodeOptions options = {});

std::string canonical_message(const Message& message);
std::string canonical_result(const DecodeResult& result);

} // namespace bufr
