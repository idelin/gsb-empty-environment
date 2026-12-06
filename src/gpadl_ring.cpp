#include "gpadl_ring/gpadl_ring.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <utility>

namespace gpadl_ring {

Status Status::failure(ErrorCode error, std::string detail) {
    return Status{error, std::move(detail)};
}

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::None: return "None";
        case ErrorCode::TruncatedPacket: return "TruncatedPacket";
        case ErrorCode::BadWireHeader: return "BadWireHeader";
        case ErrorCode::BadRange: return "BadRange";
        case ErrorCode::IntegerOverflow: return "IntegerOverflow";
        case ErrorCode::InvalidLength: return "InvalidLength";
        case ErrorCode::PfnCountMismatch: return "PfnCountMismatch";
        case ErrorCode::IncompleteFragment: return "IncompleteFragment";
        case ErrorCode::UnexpectedBody: return "UnexpectedBody";
        case ErrorCode::SequenceGap: return "SequenceGap";
        case ErrorCode::DuplicateGpadl: return "DuplicateGpadl";
        case ErrorCode::HandleCollision: return "HandleCollision";
        case ErrorCode::ChildRelidMismatch: return "ChildRelidMismatch";
        case ErrorCode::PolicyLimit: return "PolicyLimit";
        case ErrorCode::ProtectedPfn: return "ProtectedPfn";
        case ErrorCode::PartitionOverlap: return "PartitionOverlap";
        case ErrorCode::UnknownGpadl: return "UnknownGpadl";
        case ErrorCode::UnknownChannel: return "UnknownChannel";
        case ErrorCode::InvalidChannelState: return "InvalidChannelState";
        case ErrorCode::GpadlOpenTeardown: return "GpadlOpenTeardown";
        case ErrorCode::ChannelNotClosed: return "ChannelNotClosed";
        case ErrorCode::PageReferencesBusy: return "PageReferencesBusy";
        case ErrorCode::MappingUnavailable: return "MappingUnavailable";
        case ErrorCode::InvalidRingIndex: return "InvalidRingIndex";
        case ErrorCode::MisalignedRingIndex: return "MisalignedRingIndex";
        case ErrorCode::RingBoundaryExceeded: return "RingBoundaryExceeded";
        case ErrorCode::PacketTooLarge: return "PacketTooLarge";
        case ErrorCode::EmptyRing: return "EmptyRing";
        case ErrorCode::RingCursorTampered: return "RingCursorTampered";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::InvalidState: return "InvalidState";
        case ErrorCode::InternalError: return "InternalError";
    }
    return "UnknownErrorCode";
}

bool PfnInterval::contains(std::uint64_t pfn) const noexcept {
    return first_pfn <= pfn && pfn <= last_pfn;
}

PfnInterval PfnInterval::page_range(std::uint64_t first_pfn,
                                    std::uint64_t page_count) {
    PfnInterval interval{first_pfn, first_pfn};
    if (page_count > 0 && first_pfn <= std::numeric_limits<std::uint64_t>::max() - page_count + 1) {
        interval.last_pfn = first_pfn + page_count - 1;
    } else {
        interval.last_pfn = std::numeric_limits<std::uint64_t>::max();
    }
    return interval;
}

std::uint16_t load_le16(const std::byte* data) noexcept {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(data);
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[0]) |
        (static_cast<std::uint16_t>(bytes[1]) << 8));
}

std::uint32_t load_le32(const std::byte* data) noexcept {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(data);
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) |
           (static_cast<std::uint32_t>(bytes[3]) << 24);
}

std::uint64_t load_le64(const std::byte* data) noexcept {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(data);
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < 8; ++index) {
        value |= static_cast<std::uint64_t>(bytes[index]) << (8U * index);
    }
    return value;
}

void store_le16(std::byte* data, std::uint16_t value) noexcept {
    auto* bytes = reinterpret_cast<std::uint8_t*>(data);
    bytes[0] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
}

void store_le32(std::byte* data, std::uint32_t value) noexcept {
    auto* bytes = reinterpret_cast<std::uint8_t*>(data);
    bytes[0] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    bytes[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
    bytes[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
}

void store_le64(std::byte* data, std::uint64_t value) noexcept {
    auto* bytes = reinterpret_cast<std::uint8_t*>(data);
    for (std::size_t index = 0; index < 8; ++index) {
        bytes[index] = static_cast<std::uint8_t>((value >> (8U * index)) & 0xFFULL);
    }
}

Status range_expected_pfn_count(std::uint32_t byte_count,
                                std::uint32_t byte_offset,
                                std::uint64_t& pfn_count) noexcept {
    if (byte_offset >= kPageSize) {
        return Status::failure(ErrorCode::BadRange, "gpa_range byte_offset is outside its page");
    }
    if (byte_count == 0) {
        return Status::failure(ErrorCode::BadRange, "gpa_range byte_count is zero");
    }

    const std::uint64_t span = static_cast<std::uint64_t>(byte_count) + byte_offset;
    if (span > std::numeric_limits<std::uint64_t>::max() - (kPageSize - 1U)) {
        return Status::failure(ErrorCode::IntegerOverflow, "gpa_range span overflow");
    }
    pfn_count = (span + kPageSize - 1U) / kPageSize;
    return Status::success();
}

Status parse_gpadl_header_packet(ByteSpan packet,
                                 WireDialect dialect,
                                 ParsedGpadlHeader& output) {
    output = ParsedGpadlHeader{};
    output.dialect = dialect;

    const std::size_t fixed_size = dialect == WireDialect::VmbusMessage
                                       ? kVmbusGpadlHeaderFixedSize
                                       : kCompactGpadlHeaderFixedSize;
    if (packet.size() < fixed_size) {
        return Status::failure(ErrorCode::TruncatedPacket, "GPADL header is shorter than fixed header");
    }

    std::size_t offset = 0;
    if (dialect == WireDialect::VmbusMessage) {
        output.message_type = load_le32(packet.data());
        if (output.message_type != kVmbusMessageTypeGpadlHeader) {
            return Status::failure(ErrorCode::BadWireHeader, "unexpected GPADL header message type");
        }
        offset = kVmbusMessageHeaderSize;
    }

    output.child_relid = load_le32(packet.data() + offset);
    offset += sizeof(std::uint32_t);
    output.gpadl = load_le32(packet.data() + offset);
    offset += sizeof(std::uint32_t);
    output.range_buflen = load_le16(packet.data() + offset);
    offset += sizeof(std::uint16_t);
    output.rangecount = load_le16(packet.data() + offset);
    offset += sizeof(std::uint16_t);

    const std::uint64_t range_end =
        static_cast<std::uint64_t>(fixed_size) + output.range_buflen;
    if (range_end > packet.size()) {
        return Status::failure(ErrorCode::TruncatedPacket, "range_buflen extends beyond header packet");
    }
    if (range_end != packet.size()) {
        return Status::failure(ErrorCode::BadWireHeader, "GPADL header contains trailing bytes");
    }

    output.range_blob = packet.subspan(fixed_size, output.range_buflen);
    return Status::success();
}

Status parse_gpadl_body_packet(ByteSpan packet,
                               WireDialect dialect,
                               ParsedGpadlBody& output) {
    output = ParsedGpadlBody{};
    output.dialect = dialect;

    const std::size_t fixed_size = dialect == WireDialect::VmbusMessage
                                       ? kVmbusGpadlBodyFixedSize
                                       : kCompactGpadlBodyFixedSize;
    if (packet.size() < fixed_size) {
        return Status::failure(ErrorCode::TruncatedPacket, "GPADL body is shorter than fixed body");
    }

    std::size_t offset = 0;
    if (dialect == WireDialect::VmbusMessage) {
        output.message_type = load_le32(packet.data());
        if (output.message_type != kVmbusMessageTypeGpadlBody) {
            return Status::failure(ErrorCode::BadWireHeader, "unexpected GPADL body message type");
        }
        offset = kVmbusMessageHeaderSize;
    }

    output.sequence = load_le32(packet.data() + offset);
    offset += sizeof(std::uint32_t);
    output.gpadl = load_le32(packet.data() + offset);
    offset += sizeof(std::uint32_t);

    const std::size_t pfn_bytes = packet.size() - offset;
    if ((pfn_bytes % sizeof(std::uint64_t)) != 0) {
        return Status::failure(ErrorCode::InvalidLength, "GPADL body PFN array is not 64-bit aligned");
    }
    output.pfn_blob = packet.subspan(offset, pfn_bytes);
    return Status::success();
}

GpadlRegistry::GpadlRegistry(SecurityPolicy policy) : policy_(std::move(policy)) {}

Status GpadlRegistry::parse_header_ranges(const ParsedGpadlHeader& header,
                                          PendingGpadl& pending) {
    if (header.rangecount == 0) {
        return Status::failure(ErrorCode::BadRange, "GPADL header has zero ranges");
    }
    if (header.rangecount > policy_.max_ranges) {
        return Status::failure(ErrorCode::PolicyLimit, "GPADL range count exceeds policy");
    }
    if (static_cast<std::uint64_t>(header.range_buflen) <
        static_cast<std::uint64_t>(header.rangecount) * kGpaRangeHeaderSize) {
        return Status::failure(ErrorCode::BadRange, "range_buflen is smaller than range headers");
    }

    const ByteSpan blob = header.range_blob;
    std::size_t cursor = 0;
    std::uint64_t expected_pfn_total = 0;
    std::uint64_t byte_count_total = 0;
    pending.descriptor.ranges.clear();

    for (std::uint32_t range_index = 0; range_index < header.rangecount; ++range_index) {
        if (cursor + kGpaRangeHeaderSize > blob.size()) {
            return Status::failure(ErrorCode::TruncatedPacket, "truncated gpa_range header");
        }

        GpaRange range;
        range.byte_count = load_le32(blob.data() + cursor);
        range.byte_offset = load_le32(blob.data() + cursor + 4);
        cursor += kGpaRangeHeaderSize;

        std::uint64_t expected_pfns = 0;
        Status geometry = range_expected_pfn_count(range.byte_count, range.byte_offset, expected_pfns);
        if (!geometry) {
            return geometry;
        }
        if (expected_pfns > policy_.max_total_pfn_count) {
            return Status::failure(ErrorCode::PolicyLimit, "range PFN count exceeds policy");
        }
        if (expected_pfn_total > policy_.max_total_pfn_count - expected_pfns) {
            return Status::failure(ErrorCode::PolicyLimit, "total PFN count exceeds policy");
        }
        if (byte_count_total > policy_.max_total_byte_count - range.byte_count) {
            return Status::failure(ErrorCode::PolicyLimit, "total range byte count exceeds policy");
        }

        expected_pfn_total += expected_pfns;
        byte_count_total += range.byte_count;

        const bool last_range = range_index + 1 == header.rangecount;
        if (!last_range) {
            const std::uint64_t record_size =
                static_cast<std::uint64_t>(kGpaRangeHeaderSize) + expected_pfns * sizeof(std::uint64_t);
            if (cursor + record_size > blob.size()) {
                return Status::failure(ErrorCode::TruncatedPacket,
                                       "complete non-final gpa_range does not fit in header");
            }
            range.pfns.reserve(static_cast<std::size_t>(expected_pfns));
            for (std::uint64_t pfn_index = 0; pfn_index < expected_pfns; ++pfn_index) {
                range.pfns.push_back(load_le64(blob.data() + cursor + pfn_index * sizeof(std::uint64_t)));
            }
            cursor += static_cast<std::size_t>(record_size);
        } else {
            const std::size_t remaining_bytes = blob.size() - cursor;
            if ((remaining_bytes % sizeof(std::uint64_t)) != 0) {
                return Status::failure(ErrorCode::BadRange, "final range PFN data is not 8-byte aligned");
            }
            const std::size_t present_pfns = remaining_bytes / sizeof(std::uint64_t);
            if (present_pfns > expected_pfns) {
                return Status::failure(ErrorCode::BadRange, "header contains more PFNs than range geometry requires");
            }
            range.pfns.reserve(present_pfns);
            for (std::size_t pfn_index = 0; pfn_index < present_pfns; ++pfn_index) {
                range.pfns.push_back(load_le64(blob.data() + cursor + pfn_index * sizeof(std::uint64_t)));
            }
            cursor = blob.size();
        }

        pending.received_pfn_count += range.pfns.size();
        pending.descriptor.ranges.push_back(std::move(range));
    }

    if (cursor != blob.size()) {
        return Status::failure(ErrorCode::InternalError, "range parser did not consume range buffer");
    }
    if (expected_pfn_total > policy_.max_total_pfn_count) {
        return Status::failure(ErrorCode::PolicyLimit, "total PFN count exceeds policy");
    }

    pending.expected_pfn_count = expected_pfn_total;
    pending.descriptor.child_relid = header.child_relid;
    pending.descriptor.gpadl = header.gpadl;
    pending.descriptor.range_buflen = header.range_buflen;
    pending.descriptor.rangecount = header.rangecount;
    pending.descriptor.total_byte_count = byte_count_total;
    pending.descriptor.total_pfn_count = expected_pfn_total;
    pending.descriptor.complete = true;
    for (const GpaRange& range : pending.descriptor.ranges) {
        std::uint64_t expected = 0;
        if (!range_expected_pfn_count(range.byte_count, range.byte_offset, expected) ||
            range.pfns.size() != expected) {
            pending.descriptor.complete = false;
        }
    }
    return Status::success();
}

Status GpadlRegistry::validate_descriptor(const GpadlDescriptor& descriptor) const {
    if (descriptor.ranges.empty()) {
        return Status::failure(ErrorCode::BadRange, "GPADL has no ranges");
    }
    if (descriptor.ranges.size() > policy_.max_ranges) {
        return Status::failure(ErrorCode::PolicyLimit, "range count exceeds policy");
    }

    std::uint64_t total_bytes = 0;
    std::uint64_t total_pfns = 0;
    for (const GpaRange& range : descriptor.ranges) {
        std::uint64_t expected_pfns = 0;
        Status geometry = range_expected_pfn_count(range.byte_count, range.byte_offset, expected_pfns);
        if (!geometry) {
            return geometry;
        }
        if (range.pfns.size() != expected_pfns) {
            return Status::failure(ErrorCode::PfnCountMismatch,
                                  "reassembled PFN count does not match byte geometry");
        }
        if (total_bytes > policy_.max_total_byte_count - range.byte_count) {
            return Status::failure(ErrorCode::PolicyLimit, "mapping byte count exceeds policy");
        }
        if (total_pfns > policy_.max_total_pfn_count - expected_pfns) {
            return Status::failure(ErrorCode::PolicyLimit, "mapping PFN count exceeds policy");
        }
        total_bytes += range.byte_count;
        total_pfns += expected_pfns;

        for (std::uint64_t pfn : range.pfns) {
            if (pfn > (std::numeric_limits<std::uint64_t>::max() >> kPageShift)) {
                return Status::failure(ErrorCode::IntegerOverflow, "PFN physical address overflow");
            }
            for (const PfnInterval& protected_interval : policy_.protected_pfns) {
                if (protected_interval.contains(pfn)) {
                    return Status::failure(ErrorCode::ProtectedPfn,
                                          "GPADL maps a protected host PFN");
                }
            }
        }
    }

    if (total_bytes > policy_.max_total_byte_count || total_pfns > policy_.max_total_pfn_count) {
        return Status::failure(ErrorCode::PolicyLimit, "GPADL size exceeds security policy");
    }
    return Status::success();
}

Status GpadlRegistry::check_partition_overlap(const GpadlDescriptor& descriptor) const {
    const GpadlKey key{descriptor.child_relid, descriptor.gpadl};
    for (const GpaRange& range : descriptor.ranges) {
        for (std::uint64_t pfn : range.pfns) {
            auto usage = pfn_usage_.find(pfn);
            if (usage == pfn_usage_.end()) {
                continue;
            }
            for (const auto& [owner_key, reference_count] : usage->second) {
                (void)reference_count;
                if (owner_key.first != descriptor.child_relid) {
                    return Status::failure(ErrorCode::PartitionOverlap,
                                           "PFN is already owned by another child partition");
                }
            }
        }
    }
    (void)key;
    return Status::success();
}

void GpadlRegistry::install_pfn_ownership(const GpadlDescriptor& descriptor) {
    const GpadlKey key{descriptor.child_relid, descriptor.gpadl};
    for (const GpaRange& range : descriptor.ranges) {
        for (std::uint64_t pfn : range.pfns) {
            ++pfn_usage_[pfn][key];
        }
    }
}

void GpadlRegistry::remove_pfn_ownership(const GpadlDescriptor& descriptor) {
    const GpadlKey key{descriptor.child_relid, descriptor.gpadl};
    for (const GpaRange& range : descriptor.ranges) {
        for (std::uint64_t pfn : range.pfns) {
            auto usage = pfn_usage_.find(pfn);
            if (usage == pfn_usage_.end()) {
                continue;
            }
            auto owner = usage->second.find(key);
            if (owner != usage->second.end()) {
                if (owner->second <= 1) {
                    usage->second.erase(owner);
                } else {
                    --owner->second;
                }
            }
            if (usage->second.empty()) {
                pfn_usage_.erase(usage);
            }
        }
    }
}

Status GpadlRegistry::commit_pending(PendingGpadl& pending) {
    Status validation = validate_descriptor(pending.descriptor);
    if (!validation) {
        return validation;
    }
    Status overlap = check_partition_overlap(pending.descriptor);
    if (!overlap) {
        return overlap;
    }

    CommittedGpadl committed;
    committed.descriptor = std::move(pending.descriptor);
    committed.page_references = 0;
    install_pfn_ownership(committed.descriptor);
    committed_.emplace(GpadlKey{committed.descriptor.child_relid, committed.descriptor.gpadl},
                       std::move(committed));
    return Status::success();
}

void GpadlRegistry::discard_pending(const GpadlKey& key) {
    auto pending = pending_.find(key);
    if (pending == pending_.end()) {
        return;
    }
    auto owner = handle_owner_.find(key.second);
    if (owner != handle_owner_.end() && owner->second == key.first) {
        handle_owner_.erase(owner);
    }
    pending_.erase(pending);
}

Status GpadlRegistry::submit_header(ByteSpan packet, WireDialect dialect) {
    ParsedGpadlHeader header;
    Status parsed = parse_gpadl_header_packet(packet, dialect, header);
    if (!parsed) {
        return parsed;
    }

    const GpadlKey key{header.child_relid, header.gpadl};
    if (pending_.count(key) != 0 || committed_.count(key) != 0) {
        return Status::failure(ErrorCode::DuplicateGpadl, "GPADL handle already exists for child_relid");
    }
    auto owner = handle_owner_.find(header.gpadl);
    if (owner != handle_owner_.end() && owner->second != header.child_relid) {
        return Status::failure(ErrorCode::HandleCollision,
                               "GPADL handle is bound to another child_relid");
    }

    PendingGpadl pending;
    pending.child_relid = header.child_relid;
    pending.gpadl = header.gpadl;
    pending.wire_bytes = packet.size();
    pending.descriptor.total_wire_bytes = packet.size();

    Status ranges = parse_header_ranges(header, pending);
    if (!ranges) {
        return ranges;
    }

    auto inserted = pending_.emplace(key, std::move(pending));
    handle_owner_[header.gpadl] = header.child_relid;

    if (inserted.first->second.descriptor.complete) {
        Status committed = commit_pending(inserted.first->second);
        if (!committed) {
            discard_pending(key);
            return committed;
        }
        pending_.erase(inserted.first);
    }
    return Status::success();
}

Status GpadlRegistry::submit_body(ByteSpan packet,
                                 WireDialect dialect,
                                 std::uint32_t source_child_relid) {
    ParsedGpadlBody body;
    Status parsed = parse_gpadl_body_packet(packet, dialect, body);
    if (!parsed) {
        return parsed;
    }

    auto owner = handle_owner_.find(body.gpadl);
    if (owner == handle_owner_.end()) {
        return Status::failure(ErrorCode::UnknownGpadl, "GPADL body has no matching header");
    }
    if (owner->second != source_child_relid) {
        return Status::failure(ErrorCode::ChildRelidMismatch,
                              "GPADL body source child does not own the handle");
    }

    const GpadlKey key{source_child_relid, body.gpadl};
    auto pending = pending_.find(key);
    if (pending == pending_.end()) {
        if (committed_.count(key) != 0) {
            return Status::failure(ErrorCode::UnexpectedBody, "GPADL reassembly already completed");
        }
        return Status::failure(ErrorCode::UnknownGpadl, "GPADL pending assembly not found");
    }

    PendingGpadl& assembly = pending->second;
    if (body.sequence != assembly.next_sequence) {
        return Status::failure(ErrorCode::SequenceGap, "GPADL body sequence is missing, duplicate, or out of order");
    }
    if (body.pfn_blob.empty()) {
        return Status::failure(ErrorCode::InvalidLength, "GPADL body contains no PFNs");
    }

    const std::size_t body_pfn_count = body.pfn_blob.size() / sizeof(std::uint64_t);
    GpaRange& final_range = assembly.descriptor.ranges.back();
    std::uint64_t expected_final_pfns = 0;
    Status geometry = range_expected_pfn_count(final_range.byte_count,
                                               final_range.byte_offset,
                                               expected_final_pfns);
    if (!geometry) {
        discard_pending(key);
        return geometry;
    }
    const std::uint64_t needed_pfns = expected_final_pfns - final_range.pfns.size();
    if (body_pfn_count > needed_pfns) {
        return Status::failure(ErrorCode::PfnCountMismatch,
                               "GPADL body supplies more PFNs than the remaining range requires");
    }
    if (assembly.received_pfn_count > assembly.expected_pfn_count - body_pfn_count) {
        return Status::failure(ErrorCode::IntegerOverflow, "accumulated PFN count overflows expected total");
    }

    for (std::size_t index = 0; index < body_pfn_count; ++index) {
        final_range.pfns.push_back(load_le64(body.pfn_blob.data() + index * sizeof(std::uint64_t)));
    }
    assembly.received_pfn_count += static_cast<std::uint64_t>(body_pfn_count);
    ++assembly.next_sequence;
    assembly.wire_bytes += packet.size();
    assembly.descriptor.total_wire_bytes += packet.size();
    ++assembly.descriptor.fragment_count;

    bool complete = true;
    for (const GpaRange& range : assembly.descriptor.ranges) {
        std::uint64_t expected = 0;
        if (!range_expected_pfn_count(range.byte_count, range.byte_offset, expected) ||
            range.pfns.size() != expected) {
            complete = false;
            break;
        }
    }
    assembly.descriptor.complete = complete;

    if (complete) {
        Status committed = commit_pending(assembly);
        if (!committed) {
            discard_pending(key);
            return committed;
        }
        pending_.erase(pending);
    }
    return Status::success();
}

Status GpadlRegistry::retain_page_reference(std::uint32_t child_relid, std::uint32_t gpadl) {
    auto entry = committed_.find(GpadlKey{child_relid, gpadl});
    if (entry == committed_.end()) {
        return Status::failure(ErrorCode::UnknownGpadl, "cannot retain unknown GPADL");
    }
    if (entry->second.page_references == std::numeric_limits<std::uint64_t>::max()) {
        return Status::failure(ErrorCode::InvalidArgument, "GPADL page reference count overflow");
    }
    ++entry->second.page_references;
    return Status::success();
}

Status GpadlRegistry::release_page_reference(std::uint32_t child_relid, std::uint32_t gpadl) {
    auto entry = committed_.find(GpadlKey{child_relid, gpadl});
    if (entry == committed_.end()) {
        return Status::failure(ErrorCode::UnknownGpadl, "cannot release unknown GPADL");
    }
    if (entry->second.page_references == 0) {
        return Status::failure(ErrorCode::InvalidState, "GPADL page reference count is already zero");
    }
    --entry->second.page_references;
    return Status::success();
}

Status GpadlRegistry::teardown_gpadl(std::uint32_t child_relid,
                                     std::uint32_t gpadl,
                                     ChannelState channel_state) {
    const GpadlKey key{child_relid, gpadl};
    auto entry = committed_.find(key);
    if (entry == committed_.end()) {
        return Status::failure(ErrorCode::UnknownGpadl, "GPADL is not committed");
    }
    if (channel_state == ChannelState::Opened) {
        return Status::failure(ErrorCode::GpadlOpenTeardown,
                               "GPADL_TEARDOWN is rejected while channel is OPENED");
    }
    if (channel_state != ChannelState::Closed) {
        return Status::failure(ErrorCode::ChannelNotClosed,
                               "GPADL teardown requires channel to be CLOSED");
    }
    if (entry->second.page_references != 0) {
        return Status::failure(ErrorCode::PageReferencesBusy,
                               "GPADL pages still have active references");
    }

    remove_pfn_ownership(entry->second.descriptor);
    committed_.erase(entry);
    auto owner = handle_owner_.find(gpadl);
    if (owner != handle_owner_.end() && owner->second == child_relid) {
        handle_owner_.erase(owner);
    }
    return Status::success();
}

bool GpadlRegistry::contains_committed(std::uint32_t child_relid, std::uint32_t gpadl) const {
    return committed_.count(GpadlKey{child_relid, gpadl}) != 0;
}

bool GpadlRegistry::contains_pending(std::uint32_t child_relid, std::uint32_t gpadl) const {
    return pending_.count(GpadlKey{child_relid, gpadl}) != 0;
}

const GpadlDescriptor* GpadlRegistry::find_committed(std::uint32_t child_relid,
                                                     std::uint32_t gpadl) const {
    auto entry = committed_.find(GpadlKey{child_relid, gpadl});
    return entry == committed_.end() ? nullptr : &entry->second.descriptor;
}

std::uint64_t GpadlRegistry::page_reference_count(std::uint32_t child_relid,
                                                  std::uint32_t gpadl) const {
    auto entry = committed_.find(GpadlKey{child_relid, gpadl});
    return entry == committed_.end() ? 0 : entry->second.page_references;
}

std::size_t GpadlRegistry::committed_count() const noexcept { return committed_.size(); }
std::size_t GpadlRegistry::pending_count() const noexcept { return pending_.size(); }

ChannelManager::ChannelManager(SecurityPolicy policy) : registry_(std::move(policy)) {}

Status ChannelManager::add_channel(std::uint32_t child_relid, ChannelState initial_state) {
    if (channels_.count(child_relid) != 0) {
        return Status::failure(ErrorCode::InvalidArgument, "channel child_relid already registered");
    }
    channels_.emplace(child_relid, initial_state);
    return Status::success();
}

Status ChannelManager::set_channel_state(std::uint32_t child_relid, ChannelState state) {
    auto channel = channels_.find(child_relid);
    if (channel == channels_.end()) {
        return Status::failure(ErrorCode::UnknownChannel, "unknown child_relid");
    }
    channel->second = state;
    return Status::success();
}

ChannelState ChannelManager::channel_state(std::uint32_t child_relid) const {
    auto channel = channels_.find(child_relid);
    return channel == channels_.end() ? ChannelState::Created : channel->second;
}

Status ChannelManager::submit_header(ByteSpan packet, WireDialect dialect) {
    return registry_.submit_header(packet, dialect);
}

Status ChannelManager::submit_body(ByteSpan packet,
                                   WireDialect dialect,
                                   std::uint32_t source_child_relid) {
    return registry_.submit_body(packet, dialect, source_child_relid);
}

Status ChannelManager::teardown_gpadl(std::uint32_t child_relid, std::uint32_t gpadl) {
    auto channel = channels_.find(child_relid);
    if (channel == channels_.end()) {
        return Status::failure(ErrorCode::UnknownChannel, "unknown child_relid");
    }
    return registry_.teardown_gpadl(child_relid, gpadl, channel->second);
}

struct InMemoryPageSource::Page {
    alignas(kPageSize) std::array<std::byte, kPageSize> bytes{};
};

InMemoryPageSource::InMemoryPageSource() = default;
InMemoryPageSource::~InMemoryPageSource() = default;

std::byte* InMemoryPageSource::allocate_page(std::uint64_t pfn) {
    auto& page = pages_[pfn];
    if (!page) {
        page = std::make_unique<Page>();
    }
    return page->bytes.data();
}

MutableByteSpan InMemoryPageSource::page_span(std::uint64_t pfn) {
    return MutableByteSpan(allocate_page(pfn), kPageSize);
}

Status InMemoryPageSource::read_page(std::uint64_t pfn, MutableByteSpan page_buffer) const {
    if (page_buffer.size() != kPageSize) {
        return Status::failure(ErrorCode::InvalidArgument, "page buffer must be 4096 bytes");
    }
    auto page = pages_.find(pfn);
    if (page == pages_.end()) {
        return Status::failure(ErrorCode::MappingUnavailable, "PFN has no mapped page");
    }
    std::memcpy(page_buffer.data(), page->second->bytes.data(), kPageSize);
    ++read_counts_[pfn];
    return Status::success();
}

Status InMemoryPageSource::write_page(std::uint64_t pfn, ByteSpan page_buffer) {
    if (page_buffer.size() != kPageSize) {
        return Status::failure(ErrorCode::InvalidArgument, "page buffer must be 4096 bytes");
    }
    auto& page = pages_[pfn];
    if (!page) {
        page = std::make_unique<Page>();
    }
    std::memcpy(page->bytes.data(), page_buffer.data(), kPageSize);
    ++write_counts_[pfn];
    return Status::success();
}

std::uint64_t InMemoryPageSource::read_count(std::uint64_t pfn) const {
    auto count = read_counts_.find(pfn);
    return count == read_counts_.end() ? 0 : count->second;
}

std::uint64_t InMemoryPageSource::write_count(std::uint64_t pfn) const {
    auto count = write_counts_.find(pfn);
    return count == write_counts_.end() ? 0 : count->second;
}

void InMemoryPageSource::reset_counters() {
    read_counts_.clear();
    write_counts_.clear();
}

GpadlMapping::GpadlMapping(const GpadlDescriptor& descriptor, IPageSource& page_source)
    : page_source_(page_source) {
    for (const GpaRange& range : descriptor.ranges) {
        pfn_sequence_.insert(pfn_sequence_.end(), range.pfns.begin(), range.pfns.end());
    }
    mapped_size_ = static_cast<std::uint64_t>(pfn_sequence_.size()) * kPageSize;
}

Status GpadlMapping::read_bytes(std::uint64_t offset, MutableByteSpan output) const {
    if (offset > mapped_size_ || output.size() > mapped_size_ - offset) {
        return Status::failure(ErrorCode::MappingUnavailable, "mapping read crosses GPADL extent");
    }

    std::size_t done = 0;
    std::uint64_t position = offset;
    while (done < output.size()) {
        const std::uint64_t page_index = position / kPageSize;
        const std::uint32_t page_offset = static_cast<std::uint32_t>(position % kPageSize);
        if (page_index >= pfn_sequence_.size()) {
            return Status::failure(ErrorCode::MappingUnavailable, "mapping page index out of range");
        }
        const std::size_t chunk = std::min<std::size_t>(output.size() - done,
                                                        kPageSize - page_offset);
        std::array<std::byte, kPageSize> page{};
        Status read = page_source_.read_page(pfn_sequence_[static_cast<std::size_t>(page_index)],
                                             MutableByteSpan(page.data(), page.size()));
        if (!read) {
            return read;
        }
        std::memcpy(output.data() + done, page.data() + page_offset, chunk);
        done += chunk;
        position += chunk;
    }
    return Status::success();
}

Status GpadlMapping::write_bytes(std::uint64_t offset, ByteSpan input) {
    if (offset > mapped_size_ || input.size() > mapped_size_ - offset) {
        return Status::failure(ErrorCode::MappingUnavailable, "mapping write crosses GPADL extent");
    }

    std::size_t done = 0;
    std::uint64_t position = offset;
    while (done < input.size()) {
        const std::uint64_t page_index = position / kPageSize;
        const std::uint32_t page_offset = static_cast<std::uint32_t>(position % kPageSize);
        if (page_index >= pfn_sequence_.size()) {
            return Status::failure(ErrorCode::MappingUnavailable, "mapping page index out of range");
        }
        const std::uint64_t pfn = pfn_sequence_[static_cast<std::size_t>(page_index)];
        const std::size_t chunk = std::min<std::size_t>(input.size() - done,
                                                        kPageSize - page_offset);

        if (page_offset == 0 && chunk == kPageSize) {
            Status written = page_source_.write_page(pfn, input.subspan(done, chunk));
            if (!written) {
                return written;
            }
        } else {
            std::array<std::byte, kPageSize> page{};
            Status read = page_source_.read_page(pfn, MutableByteSpan(page.data(), page.size()));
            if (!read) {
                return read;
            }
            std::memcpy(page.data() + page_offset, input.data() + done, chunk);
            Status written = page_source_.write_page(pfn, ByteSpan(page.data(), page.size()));
            if (!written) {
                return written;
            }
        }
        done += chunk;
        position += chunk;
    }
    return Status::success();
}

Status GpadlMapping::load_le32(std::uint64_t offset, std::uint32_t& value) const {
    std::array<std::byte, sizeof(std::uint32_t)> raw{};
    Status read = read_bytes(offset, MutableByteSpan(raw.data(), raw.size()));
    if (!read) {
        return read;
    }
    value = ::gpadl_ring::load_le32(raw.data());
    return Status::success();
}

Status GpadlMapping::store_le32(std::uint64_t offset, std::uint32_t value) {
    std::array<std::byte, sizeof(std::uint32_t)> raw{};
    ::gpadl_ring::store_le32(raw.data(), value);
    return write_bytes(offset, ByteSpan(raw.data(), raw.size()));
}

RingView::RingView(GpadlMapping& mapping, RingLayout layout)
    : mapping_(mapping), layout_(layout) {
    Status resolved = resolve_capacity();
    (void)resolved;
}

Status RingView::resolve_capacity() {
    if (layout_.header_offset > mapping_.size() ||
        static_cast<std::uint64_t>(layout_.header_offset) + sizeof(RingIndices) > mapping_.size()) {
        return Status::failure(ErrorCode::InvalidArgument, "ring header does not fit mapping");
    }
    if (layout_.data_offset < kRingAlignment || layout_.data_offset % kRingAlignment != 0) {
        return Status::failure(ErrorCode::InvalidArgument, "ring data offset must be 8-byte aligned");
    }
    if (layout_.data_offset > mapping_.size() ||
        static_cast<std::uint64_t>(layout_.header_offset) + sizeof(RingIndices) > layout_.data_offset) {
        return Status::failure(ErrorCode::InvalidArgument, "ring data region overlaps ring header");
    }

    std::uint64_t capacity = layout_.data_capacity;
    if (capacity == 0) {
        capacity = mapping_.size() - layout_.data_offset;
    }
    if (capacity < kRingFrameHeaderSize) {
        return Status::failure(ErrorCode::InvalidArgument, "ring data capacity is too small");
    }
    if (capacity % kRingAlignment != 0) {
        return Status::failure(ErrorCode::MisalignedRingIndex, "ring data capacity must be 8-byte aligned");
    }
    if (capacity > std::numeric_limits<std::uint32_t>::max()) {
        return Status::failure(ErrorCode::InvalidArgument, "ring capacity exceeds 32-bit index range");
    }
    if (static_cast<std::uint64_t>(layout_.data_offset) + capacity > mapping_.size()) {
        return Status::failure(ErrorCode::InvalidArgument, "ring data region exceeds GPADL mapping");
    }
    capacity_ = static_cast<std::uint32_t>(capacity);
    return Status::success();
}

Status RingView::check_index(std::uint32_t index) const {
    if (capacity_ == 0 || index >= capacity_) {
        return Status::failure(ErrorCode::InvalidRingIndex, "ring index is outside data capacity");
    }
    if (index % kRingAlignment != 0) {
        return Status::failure(ErrorCode::MisalignedRingIndex, "ring index is not 8-byte aligned");
    }
    return Status::success();
}

Status RingView::snapshot_indices(RingIndices& indices) const {
    std::array<std::byte, sizeof(RingIndices)> raw{};
    Status read = mapping_.read_bytes(layout_.header_offset, MutableByteSpan(raw.data(), raw.size()));
    if (!read) {
        return read;
    }
    indices.write_index = load_le32(raw.data() + 0);
    indices.read_index = load_le32(raw.data() + 4);
    indices.interrupt_mask = load_le32(raw.data() + 8);
    return Status::success();
}

Status RingView::validate_indices(const RingIndices& indices) const {
    Status write = check_index(indices.write_index);
    if (!write) {
        return write;
    }
    return check_index(indices.read_index);
}

Status RingView::publish_read_index(std::uint32_t read_index) {
    return mapping_.store_le32(static_cast<std::uint64_t>(layout_.header_offset) + 4, read_index);
}

Status RingView::publish_write_index(std::uint32_t write_index) {
    return mapping_.store_le32(layout_.header_offset, write_index);
}

Status RingView::read_circular(std::uint32_t ring_offset, MutableByteSpan output) const {
    if (ring_offset >= capacity_) {
        return Status::failure(ErrorCode::InvalidRingIndex, "circular read offset is outside ring");
    }
    const std::uint32_t first_chunk =
        std::min<std::uint32_t>(static_cast<std::uint32_t>(output.size()), capacity_ - ring_offset);
    Status first = mapping_.read_bytes(static_cast<std::uint64_t>(layout_.data_offset) + ring_offset,
                                      MutableByteSpan(output.data(), first_chunk));
    if (!first) {
        return first;
    }
    if (output.size() > first_chunk) {
        Status wrapped = mapping_.read_bytes(layout_.data_offset,
                                             MutableByteSpan(output.data() + first_chunk,
                                                             output.size() - first_chunk));
        if (!wrapped) {
            return wrapped;
        }
    }
    return Status::success();
}

Status RingView::write_circular(std::uint32_t ring_offset, ByteSpan input) {
    if (ring_offset >= capacity_) {
        return Status::failure(ErrorCode::InvalidRingIndex, "circular write offset is outside ring");
    }
    const std::uint32_t first_chunk =
        std::min<std::uint32_t>(static_cast<std::uint32_t>(input.size()), capacity_ - ring_offset);
    Status first = mapping_.write_bytes(static_cast<std::uint64_t>(layout_.data_offset) + ring_offset,
                                         input.subspan(0, first_chunk));
    if (!first) {
        return first;
    }
    if (input.size() > first_chunk) {
        Status wrapped = mapping_.write_bytes(layout_.data_offset, input.subspan(first_chunk));
        if (!wrapped) {
            return wrapped;
        }
    }
    return Status::success();
}

std::uint32_t align_up_to(std::uint32_t value, std::uint32_t alignment) noexcept {
    if (alignment == 0) {
        return value;
    }
    const std::uint64_t aligned =
        (static_cast<std::uint64_t>(value) + alignment - 1U) / alignment * alignment;
    return static_cast<std::uint32_t>(aligned);
}

Status checked_frame_stride(std::uint32_t payload_length, std::uint32_t& stride) {
    const std::uint64_t total = static_cast<std::uint64_t>(payload_length) + kRingFrameHeaderSize;
    const std::uint64_t aligned = (total + kRingAlignment - 1U) & ~static_cast<std::uint64_t>(kRingAlignment - 1U);
    if (aligned > std::numeric_limits<std::uint32_t>::max()) {
        return Status::failure(ErrorCode::IntegerOverflow, "frame stride overflow");
    }
    stride = static_cast<std::uint32_t>(aligned);
    return Status::success();
}

RingReader::RingReader(RingView& view, std::uint32_t initial_read_index)
    : view_(view), committed_read_index_(initial_read_index) {}

Status RingReader::open(RingView& view, std::unique_ptr<RingReader>& reader) {
    RingIndices indices;
    Status snapshot = view.snapshot_indices(indices);
    if (!snapshot) {
        return snapshot;
    }
    Status valid = view.validate_indices(indices);
    if (!valid) {
        return valid;
    }
    reader.reset(new RingReader(view, indices.read_index));
    return Status::success();
}

std::uint32_t RingReader::committed_read_index() const noexcept {
    return committed_read_index_;
}

Status RingReader::read_message(std::vector<std::byte>& payload) {
    std::lock_guard<std::mutex> lock(mutex_);

    RingIndices snapshot;
    Status snapshot_status = view_.snapshot_indices(snapshot);
    if (!snapshot_status) {
        return snapshot_status;
    }
    Status index_status = view_.validate_indices(snapshot);
    if (!index_status) {
        return index_status;
    }
    if (snapshot.read_index != committed_read_index_) {
        return Status::failure(ErrorCode::RingCursorTampered,
                               "shared read_index moved outside the trusted consumer cursor");
    }

    const std::uint32_t start = snapshot.read_index;
    const std::uint32_t capacity = view_.capacity();
    if (snapshot.write_index == start) {
        return Status::failure(ErrorCode::EmptyRing, "ring has no queued message");
    }

    std::uint64_t used_distance;
    if (snapshot.write_index > start) {
        used_distance = static_cast<std::uint64_t>(snapshot.write_index) - start;
    } else {
        used_distance = static_cast<std::uint64_t>(capacity) - start + snapshot.write_index;
    }

    std::array<std::byte, kRingFrameHeaderSize> frame_header{};
    Status header_read = view_.read_circular(start, MutableByteSpan(frame_header.data(),
                                                                   frame_header.size()));
    if (!header_read) {
        return header_read;
    }

    const std::uint32_t payload_length = load_le32(frame_header.data());
    if (payload_length > view_.layout().max_message_payload) {
        return Status::failure(ErrorCode::PacketTooLarge, "frame payload exceeds configured maximum");
    }

    std::uint32_t stride = 0;
    Status stride_status = checked_frame_stride(payload_length, stride);
    if (!stride_status) {
        return stride_status;
    }
    if (stride > capacity || static_cast<std::uint64_t>(stride) > used_distance) {
        return Status::failure(ErrorCode::RingBoundaryExceeded,
                               "frame crosses the single-snapshot producer boundary");
    }

    payload.assign(payload_length, std::byte{0});
    const std::uint32_t payload_start =
        static_cast<std::uint32_t>((static_cast<std::uint64_t>(start) + kRingFrameHeaderSize) % capacity);
    Status payload_read = view_.read_circular(payload_start,
                                             MutableByteSpan(payload.data(), payload.size()));
    if (!payload_read) {
        payload.clear();
        return payload_read;
    }

    const std::uint32_t next_read =
        static_cast<std::uint32_t>((static_cast<std::uint64_t>(start) + stride) % capacity);
    Status published = view_.publish_read_index(next_read);
    if (!published) {
        payload.clear();
        return published;
    }
    committed_read_index_ = next_read;
    return Status::success();
}

RingWriter::RingWriter(RingView& view, std::uint32_t initial_write_index)
    : view_(view), committed_write_index_(initial_write_index) {}

Status RingWriter::open(RingView& view, std::unique_ptr<RingWriter>& writer) {
    RingIndices indices;
    Status snapshot = view.snapshot_indices(indices);
    if (!snapshot) {
        return snapshot;
    }
    Status valid = view.validate_indices(indices);
    if (!valid) {
        return valid;
    }
    writer.reset(new RingWriter(view, indices.write_index));
    return Status::success();
}

std::uint32_t RingWriter::committed_write_index() const noexcept {
    return committed_write_index_;
}

Status RingWriter::write_message(ByteSpan payload) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (payload.size() > view_.layout().max_message_payload) {
        return Status::failure(ErrorCode::PacketTooLarge, "message payload exceeds configured maximum");
    }

    RingIndices snapshot;
    Status snapshot_status = view_.snapshot_indices(snapshot);
    if (!snapshot_status) {
        return snapshot_status;
    }
    Status index_status = view_.validate_indices(snapshot);
    if (!index_status) {
        return index_status;
    }
    if (snapshot.write_index != committed_write_index_) {
        return Status::failure(ErrorCode::RingCursorTampered,
                              "shared write_index moved outside the trusted producer cursor");
    }

    const std::uint32_t start = snapshot.write_index;
    const std::uint32_t capacity = view_.capacity();
    std::uint64_t free_distance;
    if (snapshot.read_index == start) {
        free_distance = capacity;
    } else if (snapshot.read_index > start) {
        free_distance = static_cast<std::uint64_t>(snapshot.read_index) - start;
    } else {
        free_distance = static_cast<std::uint64_t>(capacity) - start + snapshot.read_index;
    }

    std::uint32_t stride = 0;
    Status stride_status = checked_frame_stride(static_cast<std::uint32_t>(payload.size()), stride);
    if (!stride_status) {
        return stride_status;
    }
    if (stride > capacity || static_cast<std::uint64_t>(stride) >= free_distance) {
        return Status::failure(ErrorCode::RingBoundaryExceeded, "ring has insufficient contiguous circular space");
    }

    std::vector<std::byte> frame(stride, std::byte{0});
    store_le32(frame.data(), static_cast<std::uint32_t>(payload.size()));
    if (!payload.empty()) {
        std::copy(payload.begin(), payload.end(), frame.begin() + kRingFrameHeaderSize);
    }

    Status written = view_.write_circular(start, ByteSpan(frame.data(), frame.size()));
    if (!written) {
        return written;
    }

    const std::uint32_t next_write =
        static_cast<std::uint32_t>((static_cast<std::uint64_t>(start) + stride) % capacity);
    Status published = view_.publish_write_index(next_write);
    if (!published) {
        return published;
    }
    committed_write_index_ = next_write;
    return Status::success();
}

} // namespace gpadl_ring
