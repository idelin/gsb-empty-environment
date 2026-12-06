#ifndef GPADL_RING_GPADL_RING_HPP
#define GPADL_RING_GPADL_RING_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace gpadl_ring {

inline constexpr std::uint32_t kPageSize = 4096U;
inline constexpr std::uint32_t kPageShift = 12U;
inline constexpr std::uint32_t kRingAlignment = 8U;
inline constexpr std::uint32_t kRingFrameHeaderSize = 8U;
inline constexpr std::uint32_t kDefaultMaxMessagePayload = 1U << 20;
inline constexpr std::uint64_t kDefaultMaxMappingBytes = 256ULL << 20;
inline constexpr std::uint64_t kDefaultMaxPfnCount = 262144ULL;
inline constexpr std::uint32_t kDefaultMaxRanges = 256U;

inline constexpr std::uint32_t kVmbusMessageHeaderSize = 8U;
inline constexpr std::uint32_t kCompactGpadlHeaderFixedSize = 12U;
inline constexpr std::uint32_t kVmbusGpadlHeaderFixedSize = 20U;
inline constexpr std::uint32_t kCompactGpadlBodyFixedSize = 8U;
inline constexpr std::uint32_t kVmbusGpadlBodyFixedSize = 16U;
inline constexpr std::uint32_t kGpaRangeHeaderSize = 8U;

inline constexpr std::uint32_t kVmbusMessageTypeGpadlHeader = 6U;
inline constexpr std::uint32_t kVmbusMessageTypeGpadlBody = 7U;

using ByteSpan = std::span<const std::byte>;
using MutableByteSpan = std::span<std::byte>;
using GpadlKey = std::pair<std::uint32_t, std::uint32_t>;

enum class ErrorCode : std::uint32_t {
    None = 0,
    TruncatedPacket,
    BadWireHeader,
    BadRange,
    IntegerOverflow,
    InvalidLength,
    PfnCountMismatch,
    IncompleteFragment,
    UnexpectedBody,
    SequenceGap,
    DuplicateGpadl,
    HandleCollision,
    ChildRelidMismatch,
    PolicyLimit,
    ProtectedPfn,
    PartitionOverlap,
    UnknownGpadl,
    UnknownChannel,
    InvalidChannelState,
    GpadlOpenTeardown,
    ChannelNotClosed,
    PageReferencesBusy,
    MappingUnavailable,
    InvalidRingIndex,
    MisalignedRingIndex,
    RingBoundaryExceeded,
    PacketTooLarge,
    EmptyRing,
    RingCursorTampered,
    InvalidArgument,
    InvalidState,
    InternalError
};

struct Status {
    ErrorCode code = ErrorCode::None;
    std::string message;

    bool ok() const noexcept { return code == ErrorCode::None; }
    explicit operator bool() const noexcept { return ok(); }

    static Status success() { return Status{}; }
    static Status failure(ErrorCode error, std::string detail);
};

const char* error_code_name(ErrorCode code) noexcept;

struct PfnInterval {
    std::uint64_t first_pfn = 0;
    std::uint64_t last_pfn = 0;

    bool contains(std::uint64_t pfn) const noexcept;
    static PfnInterval page_range(std::uint64_t first_pfn, std::uint64_t page_count);
};

struct SecurityPolicy {
    std::vector<PfnInterval> protected_pfns;
    std::uint64_t max_total_byte_count = kDefaultMaxMappingBytes;
    std::uint64_t max_total_pfn_count = kDefaultMaxPfnCount;
    std::uint32_t max_ranges = kDefaultMaxRanges;
    std::uint32_t max_message_payload = kDefaultMaxMessagePayload;
};

enum class WireDialect : std::uint8_t {
    Compact,
    VmbusMessage
};

enum class ChannelState : std::uint8_t {
    Created,
    Opening,
    Opened,
    Closing,
    Closed
};

struct ParsedGpadlHeader {
    WireDialect dialect = WireDialect::Compact;
    std::uint32_t message_type = 0;
    std::uint32_t child_relid = 0;
    std::uint32_t gpadl = 0;
    std::uint16_t range_buflen = 0;
    std::uint16_t rangecount = 0;
    ByteSpan range_blob;
};

struct ParsedGpadlBody {
    WireDialect dialect = WireDialect::Compact;
    std::uint32_t message_type = 0;
    std::uint32_t sequence = 0;
    std::uint32_t gpadl = 0;
    ByteSpan pfn_blob;
};

struct GpaRange {
    std::uint32_t byte_count = 0;
    std::uint32_t byte_offset = 0;
    std::vector<std::uint64_t> pfns;
};

struct GpadlDescriptor {
    std::uint32_t child_relid = 0;
    std::uint32_t gpadl = 0;
    std::uint16_t range_buflen = 0;
    std::uint16_t rangecount = 0;
    std::vector<GpaRange> ranges;
    std::uint64_t total_byte_count = 0;
    std::uint64_t total_pfn_count = 0;
    std::uint64_t total_wire_bytes = 0;
    std::uint32_t fragment_count = 0;
    bool complete = false;
};

std::uint16_t load_le16(const std::byte* data) noexcept;
std::uint32_t load_le32(const std::byte* data) noexcept;
std::uint64_t load_le64(const std::byte* data) noexcept;
void store_le16(std::byte* data, std::uint16_t value) noexcept;
void store_le32(std::byte* data, std::uint32_t value) noexcept;
void store_le64(std::byte* data, std::uint64_t value) noexcept;

Status range_expected_pfn_count(std::uint32_t byte_count,
                                std::uint32_t byte_offset,
                                std::uint64_t& pfn_count) noexcept;

Status parse_gpadl_header_packet(ByteSpan packet,
                                 WireDialect dialect,
                                 ParsedGpadlHeader& output);

Status parse_gpadl_body_packet(ByteSpan packet,
                               WireDialect dialect,
                               ParsedGpadlBody& output);

class GpadlRegistry {
public:
    explicit GpadlRegistry(SecurityPolicy policy = SecurityPolicy{});

    Status submit_header(ByteSpan packet, WireDialect dialect);
    Status submit_body(ByteSpan packet,
                       WireDialect dialect,
                       std::uint32_t source_child_relid);

    Status retain_page_reference(std::uint32_t child_relid, std::uint32_t gpadl);
    Status release_page_reference(std::uint32_t child_relid, std::uint32_t gpadl);
    Status teardown_gpadl(std::uint32_t child_relid,
                          std::uint32_t gpadl,
                          ChannelState channel_state);

    bool contains_committed(std::uint32_t child_relid, std::uint32_t gpadl) const;
    bool contains_pending(std::uint32_t child_relid, std::uint32_t gpadl) const;
    const GpadlDescriptor* find_committed(std::uint32_t child_relid,
                                         std::uint32_t gpadl) const;
    std::uint64_t page_reference_count(std::uint32_t child_relid,
                                        std::uint32_t gpadl) const;
    std::size_t committed_count() const noexcept;
    std::size_t pending_count() const noexcept;
    const SecurityPolicy& policy() const noexcept { return policy_; }

private:
    struct PendingGpadl {
        std::uint32_t child_relid = 0;
        std::uint32_t gpadl = 0;
        std::uint32_t next_sequence = 0;
        std::uint64_t expected_pfn_count = 0;
        std::uint64_t received_pfn_count = 0;
        std::uint64_t wire_bytes = 0;
        GpadlDescriptor descriptor;
    };

    struct CommittedGpadl {
        GpadlDescriptor descriptor;
        std::uint64_t page_references = 0;
    };

    SecurityPolicy policy_;
    std::map<GpadlKey, PendingGpadl> pending_;
    std::map<GpadlKey, CommittedGpadl> committed_;
    std::map<std::uint32_t, std::uint32_t> handle_owner_;
    std::map<std::uint64_t, std::map<GpadlKey, std::uint64_t>> pfn_usage_;

    Status parse_header_ranges(const ParsedGpadlHeader& header, PendingGpadl& pending);
    Status validate_descriptor(const GpadlDescriptor& descriptor) const;
    Status check_partition_overlap(const GpadlDescriptor& descriptor) const;
    Status commit_pending(PendingGpadl& pending);
    void install_pfn_ownership(const GpadlDescriptor& descriptor);
    void remove_pfn_ownership(const GpadlDescriptor& descriptor);
    void discard_pending(const GpadlKey& key);
};

class ChannelManager {
public:
    explicit ChannelManager(SecurityPolicy policy = SecurityPolicy{});

    Status add_channel(std::uint32_t child_relid,
                       ChannelState initial_state = ChannelState::Closed);
    Status set_channel_state(std::uint32_t child_relid, ChannelState state);
    ChannelState channel_state(std::uint32_t child_relid) const;

    Status submit_header(ByteSpan packet, WireDialect dialect);
    Status submit_body(ByteSpan packet,
                       WireDialect dialect,
                       std::uint32_t source_child_relid);
    Status teardown_gpadl(std::uint32_t child_relid, std::uint32_t gpadl);

    GpadlRegistry& registry() noexcept { return registry_; }
    const GpadlRegistry& registry() const noexcept { return registry_; }

private:
    GpadlRegistry registry_;
    std::map<std::uint32_t, ChannelState> channels_;
};

class IPageSource {
public:
    virtual ~IPageSource() = default;

    virtual Status read_page(std::uint64_t pfn, MutableByteSpan page_buffer) const = 0;
    virtual Status write_page(std::uint64_t pfn, ByteSpan page_buffer) = 0;
};

class InMemoryPageSource final : public IPageSource {
public:
    InMemoryPageSource();
    ~InMemoryPageSource() override;

    std::byte* allocate_page(std::uint64_t pfn);
    MutableByteSpan page_span(std::uint64_t pfn);

    Status read_page(std::uint64_t pfn, MutableByteSpan page_buffer) const override;
    Status write_page(std::uint64_t pfn, ByteSpan page_buffer) override;

    std::uint64_t read_count(std::uint64_t pfn) const;
    std::uint64_t write_count(std::uint64_t pfn) const;
    void reset_counters();

private:
    struct Page;

    std::map<std::uint64_t, std::unique_ptr<Page>> pages_;
    mutable std::map<std::uint64_t, std::uint64_t> read_counts_;
    std::map<std::uint64_t, std::uint64_t> write_counts_;
};

class GpadlMapping {
public:
    GpadlMapping(const GpadlDescriptor& descriptor, IPageSource& page_source);

    std::uint64_t size() const noexcept { return mapped_size_; }
    const std::vector<std::uint64_t>& pfn_sequence() const noexcept { return pfn_sequence_; }

    Status read_bytes(std::uint64_t offset, MutableByteSpan output) const;
    Status write_bytes(std::uint64_t offset, ByteSpan input);

    Status load_le32(std::uint64_t offset, std::uint32_t& value) const;
    Status store_le32(std::uint64_t offset, std::uint32_t value);

private:
    IPageSource& page_source_;
    std::vector<std::uint64_t> pfn_sequence_;
    std::uint64_t mapped_size_ = 0;
};

struct RingLayout {
    std::uint32_t header_offset = 0;
    std::uint32_t data_offset = kPageSize;
    std::uint32_t data_capacity = 0;
    std::uint32_t max_message_payload = kDefaultMaxMessagePayload;
};

struct RingIndices {
    std::uint32_t write_index = 0;
    std::uint32_t read_index = 0;
    std::uint32_t interrupt_mask = 0;
};

class RingView {
public:
    RingView(GpadlMapping& mapping, RingLayout layout);

    const RingLayout& layout() const noexcept { return layout_; }
    std::uint32_t capacity() const noexcept { return capacity_; }

    Status snapshot_indices(RingIndices& indices) const;
    Status validate_indices(const RingIndices& indices) const;
    Status publish_read_index(std::uint32_t read_index);
    Status publish_write_index(std::uint32_t write_index);

    Status read_circular(std::uint32_t ring_offset, MutableByteSpan output) const;
    Status write_circular(std::uint32_t ring_offset, ByteSpan input);

private:
    GpadlMapping& mapping_;
    RingLayout layout_;
    std::uint32_t capacity_ = 0;

    Status resolve_capacity();
    Status check_index(std::uint32_t index) const;
};

class RingBinding {
public:
    RingBinding(const GpadlDescriptor& descriptor,
                IPageSource& page_source,
                RingLayout layout)
        : descriptor_(descriptor), mapping_(descriptor_, page_source), view_(mapping_, layout) {}

    const GpadlDescriptor& descriptor() const noexcept { return descriptor_; }
    GpadlMapping& mapping() noexcept { return mapping_; }
    RingView& view() noexcept { return view_; }

private:
    GpadlDescriptor descriptor_;
    GpadlMapping mapping_;
    RingView view_;
};

class RingReader {
public:
    static Status open(RingView& view, std::unique_ptr<RingReader>& reader);

    Status read_message(std::vector<std::byte>& payload);
    std::uint32_t committed_read_index() const noexcept;

private:
    RingReader(RingView& view, std::uint32_t initial_read_index);

    RingView& view_;
    std::uint32_t committed_read_index_;
    std::mutex mutex_;
};

class RingWriter {
public:
    static Status open(RingView& view, std::unique_ptr<RingWriter>& writer);

    Status write_message(ByteSpan payload);
    std::uint32_t committed_write_index() const noexcept;

private:
    RingWriter(RingView& view, std::uint32_t initial_write_index);

    RingView& view_;
    std::uint32_t committed_write_index_;
    std::mutex mutex_;
};

std::uint32_t align_up_to(std::uint32_t value, std::uint32_t alignment) noexcept;
Status checked_frame_stride(std::uint32_t payload_length, std::uint32_t& stride);

} // namespace gpadl_ring

#endif
