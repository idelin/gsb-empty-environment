#include "gpadl_ring/gpadl_ring.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace gpadl_ring;

namespace {

int g_checks = 0;
int g_failures = 0;

void report_check(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "CHECK failed: " << expression << " at " << file << ':' << line << '\n';
    }
}

#define CHECK(condition) report_check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define CHECK_OK(status)                                                                          \
    do {                                                                                         \
        Status check_status_ = (status);                                                        \
        if (!check_status_.ok()) {                                                               \
            ++g_checks;                                                                          \
            ++g_failures;                                                                        \
            std::cerr << "CHECK_OK failed: " << #status << " -> "                               \
                      << error_code_name(check_status_.code) << ": " << check_status_.message     \
                      << " at " << __FILE__ << ':' << __LINE__ << '\n';                           \
        } else {                                                                                 \
            ++g_checks;                                                                          \
        }                                                                                        \
    } while (false)

#define CHECK_ERROR(status, expected_code)                                                        \
    do {                                                                                         \
        Status check_status_ = (status);                                                        \
        ++g_checks;                                                                              \
        if (check_status_.code != (expected_code)) {                                             \
            ++g_failures;                                                                        \
            std::cerr << "CHECK_ERROR failed: " << #status << " expected "                        \
                      << error_code_name(expected_code) << " got "                               \
                      << error_code_name(check_status_.code) << ": " << check_status_.message   \
                      << " at " << __FILE__ << ':' << __LINE__ << '\n';                           \
        }                                                                                        \
    } while (false)

void append_u16(std::vector<std::byte>& packet, std::uint16_t value) {
    std::byte bytes[2];
    store_le16(bytes, value);
    packet.insert(packet.end(), bytes, bytes + sizeof(bytes));
}

void append_u32(std::vector<std::byte>& packet, std::uint32_t value) {
    std::byte bytes[4];
    store_le32(bytes, value);
    packet.insert(packet.end(), bytes, bytes + sizeof(bytes));
}

void append_u64(std::vector<std::byte>& packet, std::uint64_t value) {
    std::byte bytes[8];
    store_le64(bytes, value);
    packet.insert(packet.end(), bytes, bytes + sizeof(bytes));
}

std::vector<std::uint64_t> pfn_sequence(std::uint64_t first_pfn, std::uint32_t count) {
    std::vector<std::uint64_t> pfns;
    pfns.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        pfns.push_back(first_pfn + index);
    }
    return pfns;
}

std::vector<std::byte> make_range_blob(std::uint32_t byte_count,
                                       std::uint32_t byte_offset,
                                       const std::vector<std::uint64_t>& pfns) {
    std::vector<std::byte> blob;
    append_u32(blob, byte_count);
    append_u32(blob, byte_offset);
    for (std::uint64_t pfn : pfns) {
        append_u64(blob, pfn);
    }
    return blob;
}

std::vector<std::byte> make_header_packet(WireDialect dialect,
                                         std::uint32_t child_relid,
                                         std::uint32_t gpadl,
                                         std::uint16_t range_buflen,
                                         std::uint16_t rangecount,
                                         const std::vector<std::byte>& range_blob) {
    std::vector<std::byte> packet;
    if (dialect == WireDialect::VmbusMessage) {
        append_u32(packet, kVmbusMessageTypeGpadlHeader);
        append_u32(packet, 0);
    }
    append_u32(packet, child_relid);
    append_u32(packet, gpadl);
    append_u16(packet, range_buflen);
    append_u16(packet, rangecount);
    packet.insert(packet.end(), range_blob.begin(), range_blob.end());
    return packet;
}

std::vector<std::byte> make_complete_header(WireDialect dialect,
                                           std::uint32_t child_relid,
                                           std::uint32_t gpadl,
                                           const std::vector<std::uint64_t>& pfns,
                                           std::uint32_t byte_offset = 0) {
    const std::uint32_t byte_count = static_cast<std::uint32_t>(pfns.size() * kPageSize);
    std::vector<std::byte> range_blob = make_range_blob(byte_count, byte_offset, pfns);
    return make_header_packet(dialect, child_relid, gpadl,
                               static_cast<std::uint16_t>(range_blob.size()), 1, range_blob);
}

std::vector<std::byte> make_body_packet(WireDialect dialect,
                                        std::uint32_t gpadl,
                                        std::uint32_t sequence,
                                        const std::vector<std::uint64_t>& pfns) {
    std::vector<std::byte> packet;
    if (dialect == WireDialect::VmbusMessage) {
        append_u32(packet, kVmbusMessageTypeGpadlBody);
        append_u32(packet, 0);
    }
    append_u32(packet, sequence);
    append_u32(packet, gpadl);
    for (std::uint64_t pfn : pfns) {
        append_u64(packet, pfn);
    }
    return packet;
}

struct RingEnvironment {
    InMemoryPageSource pages;
    GpadlDescriptor descriptor;
    std::unique_ptr<GpadlMapping> mapping;
    std::unique_ptr<RingView> view;
    RingLayout layout;

    RingEnvironment(std::uint32_t child_relid,
                    std::uint32_t gpadl,
                    std::uint64_t pfn_base,
                    std::uint32_t page_count,
                    std::uint32_t data_capacity) {
        std::vector<std::uint64_t> pfns = pfn_sequence(pfn_base, page_count);
        for (std::uint64_t pfn : pfns) {
            pages.allocate_page(pfn);
        }

        descriptor.child_relid = child_relid;
        descriptor.gpadl = gpadl;
        descriptor.rangecount = 1;
        descriptor.complete = true;
        GpaRange range;
        range.byte_count = page_count * kPageSize;
        range.byte_offset = 0;
        range.pfns = pfns;
        descriptor.ranges.push_back(range);
        descriptor.total_pfn_count = page_count;
        descriptor.total_byte_count = page_count * kPageSize;

        mapping = std::make_unique<GpadlMapping>(descriptor, pages);
        layout.header_offset = 0;
        layout.data_offset = kPageSize;
        layout.data_capacity = data_capacity;
        view = std::make_unique<RingView>(*mapping, layout);
    }
};

void test_wire_codec_bounds() {
    std::vector<std::byte> truncated(10, std::byte{0});
    ParsedGpadlHeader header;
    CHECK_ERROR(parse_gpadl_header_packet(truncated, WireDialect::Compact, header),
                ErrorCode::TruncatedPacket);

    std::vector<std::byte> trailing = make_complete_header(
        WireDialect::Compact, 1, 2, pfn_sequence(0x1000, 1));
    trailing.push_back(std::byte{0xAA});
    CHECK_ERROR(parse_gpadl_header_packet(trailing, WireDialect::Compact, header),
                ErrorCode::BadWireHeader);

    std::vector<std::byte> bad_body;
    append_u32(bad_body, 0);
    append_u32(bad_body, 1);
    bad_body.push_back(std::byte{0});
    ParsedGpadlBody body;
    CHECK_ERROR(parse_gpadl_body_packet(bad_body, WireDialect::Compact, body),
                ErrorCode::InvalidLength);

    std::vector<std::byte> full_header = make_complete_header(
        WireDialect::VmbusMessage, 9, 10, pfn_sequence(0x2000, 2), 0);
    CHECK_OK(parse_gpadl_header_packet(full_header, WireDialect::VmbusMessage, header));
    CHECK(header.child_relid == 9);
    CHECK(header.gpadl == 10);
    CHECK(header.rangecount == 1);
    CHECK(header.range_blob.size() == kGpaRangeHeaderSize + 2 * sizeof(std::uint64_t));
}

void test_multi_fragment_reassembly_and_ring(WireDialect dialect) {
    SecurityPolicy policy;
    policy.protected_pfns.push_back(PfnInterval{0x00000, 0x00100});
    policy.protected_pfns.push_back(PfnInterval{0xF0000, 0xFFFFF});
    GpadlRegistry registry(policy);

    const std::uint32_t child = dialect == WireDialect::VmbusMessage ? 101U : 202U;
    const std::uint32_t handle = dialect == WireDialect::VmbusMessage ? 401U : 402U;
    const std::uint64_t pfn_base = 0x10000ULL;
    const std::vector<std::uint64_t> all_pfns = pfn_sequence(pfn_base, 7);
    const std::vector<std::uint64_t> header_pfns{all_pfns[0], all_pfns[1]};

    std::vector<std::byte> range_blob =
        make_range_blob(7U * kPageSize, 0, header_pfns);
    std::vector<std::byte> header_packet = make_header_packet(
        dialect, child, handle, static_cast<std::uint16_t>(range_blob.size()), 1, range_blob);

    CHECK_OK(registry.submit_header(header_packet, dialect));
    CHECK(registry.contains_pending(child, handle));
    CHECK(!registry.contains_committed(child, handle));

    std::vector<std::byte> body_one = make_body_packet(
        dialect, handle, 0, std::vector<std::uint64_t>{all_pfns[2], all_pfns[3]});
    CHECK_OK(registry.submit_body(body_one, dialect, child));
    CHECK(registry.contains_pending(child, handle));

    std::vector<std::byte> body_two = make_body_packet(
        dialect, handle, 1,
        std::vector<std::uint64_t>{all_pfns[4], all_pfns[5], all_pfns[6]});
    CHECK_OK(registry.submit_body(body_two, dialect, child));
    CHECK(!registry.contains_pending(child, handle));
    CHECK(registry.contains_committed(child, handle));

    const GpadlDescriptor* descriptor = registry.find_committed(child, handle);
    CHECK(descriptor != nullptr);
    if (descriptor != nullptr) {
        CHECK(descriptor->total_pfn_count == 7);
        CHECK(descriptor->total_byte_count == 7U * kPageSize);
        CHECK(descriptor->ranges.size() == 1);
        CHECK(descriptor->ranges[0].pfns == all_pfns);
        CHECK(descriptor->fragment_count == 2);
        CHECK(descriptor->complete);
    }

    InMemoryPageSource ring_pages;
    for (std::uint64_t pfn : all_pfns) {
        ring_pages.allocate_page(pfn);
    }
    RingLayout ring_layout;
    ring_layout.data_capacity = kPageSize;
    RingBinding ring_binding(*descriptor, ring_pages, ring_layout);
    RingView& ring = ring_binding.view();
    std::unique_ptr<RingWriter> writer;
    std::unique_ptr<RingReader> reader;
    CHECK_OK(RingWriter::open(ring, writer));
    CHECK_OK(RingReader::open(ring, reader));

    const std::vector<std::byte> first_payload(3992, std::byte{0x5A});
    CHECK_OK(writer->write_message(first_payload));
    CHECK(writer->committed_write_index() == 4000U);

    std::vector<std::byte> received;
    CHECK_OK(reader->read_message(received));
    CHECK(received.size() == first_payload.size());
    CHECK(std::equal(received.begin(), received.end(), first_payload.begin()));
    CHECK(reader->committed_read_index() == 4000U);

    std::vector<std::byte> second_payload(100);
    for (std::uint32_t index = 0; index < second_payload.size(); ++index) {
        second_payload[index] = static_cast<std::byte>(index & 0xFFU);
    }
    CHECK_OK(writer->write_message(second_payload));
    CHECK(writer->committed_write_index() == 16U);

    CHECK_OK(reader->read_message(received));
    CHECK(received.size() == second_payload.size());
    CHECK(std::equal(received.begin(), received.end(), second_payload.begin()));
    CHECK(reader->committed_read_index() == 16U);

    Status empty = reader->read_message(received);
    CHECK_ERROR(empty, ErrorCode::EmptyRing);

    CHECK_OK(ring.publish_read_index(0));
    Status replayed = reader->read_message(received);
    CHECK_ERROR(replayed, ErrorCode::RingCursorTampered);
}

void test_reassembly_length_and_sequence_attacks() {
    GpadlRegistry registry(SecurityPolicy{});

    std::vector<std::byte> zero_buflen = make_header_packet(
        WireDialect::Compact, 300, 301, 0, 1, {});
    CHECK_ERROR(registry.submit_header(zero_buflen, WireDialect::Compact),
                ErrorCode::BadRange);

    SecurityPolicy overflow_policy;
    overflow_policy.max_total_pfn_count = 16;
    GpadlRegistry overflow_registry(overflow_policy);
    std::vector<std::byte> huge_range = make_range_blob(0xFFFFFFFFU, 0x0FFFU, {});
    std::vector<std::byte> huge_header = make_header_packet(
        WireDialect::Compact, 302, 303,
        static_cast<std::uint16_t>(huge_range.size()), 1, huge_range);
    CHECK_ERROR(overflow_registry.submit_header(huge_header, WireDialect::Compact),
                ErrorCode::PolicyLimit);

    const std::uint32_t child = 400;
    const std::uint32_t handle = 401;
    const std::uint64_t base = 0x80000ULL;
    std::vector<std::byte> one_pfn_blob =
        make_range_blob(2U * kPageSize, 0, std::vector<std::uint64_t>{base});
    std::vector<std::byte> header = make_header_packet(
        WireDialect::Compact, child, handle,
        static_cast<std::uint16_t>(one_pfn_blob.size()), 1, one_pfn_blob);
    CHECK_OK(registry.submit_header(header, WireDialect::Compact));
    CHECK(registry.contains_pending(child, handle));

    std::vector<std::byte> oversized_body = make_body_packet(
        WireDialect::Compact, handle, 0,
        std::vector<std::uint64_t>{base + 1, base + 2});
    CHECK_ERROR(registry.submit_body(oversized_body, WireDialect::Compact, child),
                ErrorCode::PfnCountMismatch);
    CHECK(registry.contains_pending(child, handle));

    std::vector<std::byte> correct_body = make_body_packet(
        WireDialect::Compact, handle, 0, std::vector<std::uint64_t>{base + 1});
    CHECK_OK(registry.submit_body(correct_body, WireDialect::Compact, child));
    CHECK(registry.contains_committed(child, handle));

    std::vector<std::byte> gap_header_blob =
        make_range_blob(2U * kPageSize, 0, {});
    std::vector<std::byte> gap_header = make_header_packet(
        WireDialect::Compact, 402, 403,
        static_cast<std::uint16_t>(gap_header_blob.size()), 1, gap_header_blob);
    CHECK_OK(registry.submit_header(gap_header, WireDialect::Compact));
    std::vector<std::byte> gap_body = make_body_packet(
        WireDialect::Compact, 403, 1, pfn_sequence(0x81000, 2));
    CHECK_ERROR(registry.submit_body(gap_body, WireDialect::Compact, 402),
                ErrorCode::SequenceGap);
    std::vector<std::byte> ordered_body = make_body_packet(
        WireDialect::Compact, 403, 0, pfn_sequence(0x81000, 2));
    CHECK_OK(registry.submit_body(ordered_body, WireDialect::Compact, 402));
    CHECK(registry.contains_committed(402, 403));
}

void test_pfn_identity_and_overlap() {
    SecurityPolicy policy;
    policy.protected_pfns.push_back(PfnInterval{0x00000ULL, 0x00100ULL});
    policy.protected_pfns.push_back(PfnInterval::page_range(0xF0000ULL, 16));
    GpadlRegistry registry(policy);

    std::vector<std::byte> child_a = make_complete_header(
        WireDialect::Compact, 1, 10, std::vector<std::uint64_t>{0x30000, 0x30001, 0x30002});
    CHECK_OK(registry.submit_header(child_a, WireDialect::Compact));
    CHECK(registry.contains_committed(1, 10));

    std::vector<std::byte> overlap = make_complete_header(
        WireDialect::Compact, 2, 20,
        std::vector<std::uint64_t>{0x40000, 0x30002, 0x40002});
    CHECK_ERROR(registry.submit_header(overlap, WireDialect::Compact),
                ErrorCode::PartitionOverlap);
    CHECK(!registry.contains_committed(2, 20));

    std::vector<std::byte> protected_pfn = make_complete_header(
        WireDialect::Compact, 3, 30, std::vector<std::uint64_t>{0x00001});
    CHECK_ERROR(registry.submit_header(protected_pfn, WireDialect::Compact),
                ErrorCode::ProtectedPfn);
    CHECK(!registry.contains_committed(3, 30));

    std::vector<std::byte> handle_collision = make_complete_header(
        WireDialect::Compact, 4, 10, std::vector<std::uint64_t>{0x50000});
    CHECK_ERROR(registry.submit_header(handle_collision, WireDialect::Compact),
                ErrorCode::HandleCollision);

    CHECK_ERROR(registry.submit_header(child_a, WireDialect::Compact),
                ErrorCode::DuplicateGpadl);

    std::vector<std::byte> theft_header_blob =
        make_range_blob(2U * kPageSize, 0, std::vector<std::uint64_t>{0x60000});
    std::vector<std::byte> theft_header = make_header_packet(
        WireDialect::Compact, 5, 50,
        static_cast<std::uint16_t>(theft_header_blob.size()), 1, theft_header_blob);
    CHECK_OK(registry.submit_header(theft_header, WireDialect::Compact));
    std::vector<std::byte> theft_body = make_body_packet(
        WireDialect::Compact, 50, 0, std::vector<std::uint64_t>{0x60001});
    CHECK_ERROR(registry.submit_body(theft_body, WireDialect::Compact, 6),
                ErrorCode::ChildRelidMismatch);
    CHECK(registry.contains_pending(5, 50));

    CHECK_OK(registry.submit_body(theft_body, WireDialect::Compact, 5));
    CHECK(registry.contains_committed(5, 50));

    CHECK_OK(registry.teardown_gpadl(1, 10, ChannelState::Closed));
    std::vector<std::byte> reused_overlap = make_complete_header(
        WireDialect::Compact, 2, 20,
        std::vector<std::uint64_t>{0x30002, 0x40000});
    CHECK_OK(registry.submit_header(reused_overlap, WireDialect::Compact));
    CHECK(registry.contains_committed(2, 20));
}

void test_ring_index_and_length_tampering() {
    {
        RingEnvironment env(700, 701, 0x90000, 2, kPageSize);
        CHECK_OK(env.view->publish_read_index(kPageSize + 16));
        std::unique_ptr<RingReader> reader;
        CHECK_ERROR(RingReader::open(*env.view, reader), ErrorCode::InvalidRingIndex);
    }

    {
        RingEnvironment env(702, 703, 0x91000, 2, kPageSize);
        CHECK_OK(env.view->publish_read_index(12));
        std::unique_ptr<RingReader> reader;
        CHECK_ERROR(RingReader::open(*env.view, reader), ErrorCode::MisalignedRingIndex);
    }

    {
        RingEnvironment env(704, 705, 0x92000, 2, kPageSize);
        std::unique_ptr<RingReader> reader;
        CHECK_OK(RingReader::open(*env.view, reader));
        CHECK_OK(env.view->publish_write_index(kPageSize + 8));
        std::vector<std::byte> payload;
        CHECK_ERROR(reader->read_message(payload), ErrorCode::InvalidRingIndex);
    }

    {
        RingEnvironment env(706, 707, 0x93000, 2, kPageSize);
        std::unique_ptr<RingReader> reader;
        CHECK_OK(RingReader::open(*env.view, reader));
        CHECK_OK(env.mapping->store_le32(env.layout.data_offset, 4000));
        CHECK_OK(env.view->publish_write_index(64));
        std::vector<std::byte> payload;
        CHECK_ERROR(reader->read_message(payload), ErrorCode::RingBoundaryExceeded);
    }

    {
        RingEnvironment env(708, 709, 0x94000, 2, kPageSize);
        std::unique_ptr<RingReader> reader;
        CHECK_OK(RingReader::open(*env.view, reader));
        CHECK_OK(env.mapping->store_le32(env.layout.data_offset,
                                         kDefaultMaxMessagePayload + 1U));
        CHECK_OK(env.view->publish_write_index(kPageSize - 8));
        std::vector<std::byte> payload;
        CHECK_ERROR(reader->read_message(payload), ErrorCode::PacketTooLarge);
    }

    {
        RingEnvironment env(710, 711, 0x95000, 2, kPageSize);
        CHECK_OK(env.view->publish_read_index(kPageSize - 8));
        CHECK_OK(env.view->publish_write_index(8));
        CHECK_OK(env.mapping->store_le32(env.layout.data_offset + kPageSize - 8, 100));
        std::unique_ptr<RingReader> reader;
        CHECK_OK(RingReader::open(*env.view, reader));
        std::vector<std::byte> payload;
        CHECK_ERROR(reader->read_message(payload), ErrorCode::RingBoundaryExceeded);
    }
}

void test_lifecycle_teardown_guards() {
    ChannelManager manager(SecurityPolicy{});
    CHECK_OK(manager.add_channel(800, ChannelState::Opened));

    std::vector<std::byte> header = make_complete_header(
        WireDialect::VmbusMessage, 800, 801,
        std::vector<std::uint64_t>{0xA0000, 0xA0001});
    CHECK_OK(manager.submit_header(header, WireDialect::VmbusMessage));
    CHECK(manager.registry().contains_committed(800, 801));

    CHECK_ERROR(manager.teardown_gpadl(800, 801), ErrorCode::GpadlOpenTeardown);
    CHECK(manager.registry().contains_committed(800, 801));

    CHECK_OK(manager.set_channel_state(800, ChannelState::Closing));
    CHECK_ERROR(manager.teardown_gpadl(800, 801), ErrorCode::ChannelNotClosed);

    CHECK_OK(manager.set_channel_state(800, ChannelState::Closed));
    CHECK_OK(manager.registry().retain_page_reference(800, 801));
    CHECK(manager.registry().page_reference_count(800, 801) == 1);
    CHECK_ERROR(manager.teardown_gpadl(800, 801), ErrorCode::PageReferencesBusy);
    CHECK(manager.registry().contains_committed(800, 801));

    CHECK_OK(manager.registry().release_page_reference(800, 801));
    CHECK_OK(manager.teardown_gpadl(800, 801));
    CHECK(!manager.registry().contains_committed(800, 801));
    CHECK_ERROR(manager.teardown_gpadl(800, 801), ErrorCode::UnknownGpadl);

    CHECK_ERROR(manager.teardown_gpadl(999, 1), ErrorCode::UnknownChannel);
}

void test_bidirectional_ring_with_two_bindings() {
    RingEnvironment outbound(900, 901, 0xB0000, 4, 3 * kPageSize);
    RingEnvironment inbound(902, 903, 0xB1000, 4, 3 * kPageSize);

    std::unique_ptr<RingWriter> outbound_writer;
    std::unique_ptr<RingReader> outbound_reader;
    std::unique_ptr<RingWriter> inbound_writer;
    std::unique_ptr<RingReader> inbound_reader;
    CHECK_OK(RingWriter::open(*outbound.view, outbound_writer));
    CHECK_OK(RingReader::open(*outbound.view, outbound_reader));
    CHECK_OK(RingWriter::open(*inbound.view, inbound_writer));
    CHECK_OK(RingReader::open(*inbound.view, inbound_reader));

    const std::vector<std::byte> host_to_child{std::byte{'h'}, std::byte{'e'}, std::byte{'l'},
                                               std::byte{'l'}, std::byte{'o'}};
    const std::vector<std::byte> child_to_host{std::byte{'w'}, std::byte{'o'}, std::byte{'r'},
                                               std::byte{'l'}, std::byte{'d'}, std::byte{'!'}};

    CHECK_OK(outbound_writer->write_message(host_to_child));
    CHECK_OK(inbound_writer->write_message(child_to_host));

    std::vector<std::byte> received;
    CHECK_OK(outbound_reader->read_message(received));
    CHECK(received == host_to_child);
    CHECK_OK(inbound_reader->read_message(received));
    CHECK(received == child_to_host);
}

} // namespace

int main() {
    test_wire_codec_bounds();
    test_multi_fragment_reassembly_and_ring(WireDialect::Compact);
    test_multi_fragment_reassembly_and_ring(WireDialect::VmbusMessage);
    test_reassembly_length_and_sequence_attacks();
    test_pfn_identity_and_overlap();
    test_ring_index_and_length_tampering();
    test_lifecycle_teardown_guards();
    test_bidirectional_ring_with_two_bindings();

    std::cout << "gpadl_ring tests: " << g_checks << " checks, " << g_failures << " failures\n";
    if (g_failures != 0) {
        return 1;
    }
    std::cout << "All tests passed\n";
    return 0;
}
