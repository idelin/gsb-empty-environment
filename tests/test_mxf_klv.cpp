#include "mxf_klv/mxf_klv.hpp"
#include "mxf_klv/recording_listener.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace mxf_klv;

namespace {

int g_failures = 0;
int g_checks = 0;

void check_true(bool condition, const char* file, int line,
                const std::string& expression) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "CHECK FAILED " << file << ':' << line << " "
                  << expression << '\n';
    }
}

#define CHECK(condition) \
    check_true(static_cast<bool>(condition), __FILE__, __LINE__, #condition)

#define CHECK_EQ(actual, expected)                                              \
    do {                                                                       \
        auto&& actual_value = (actual);                                        \
        auto&& expected_value = (expected);                                    \
        ++g_checks;                                                            \
        if (!(actual_value == expected_value)) {                               \
            ++g_failures;                                                      \
            std::cerr << "CHECK_EQ FAILED " << __FILE__ << ':' << __LINE__     \
                      << " " << #actual << " != " << #expected << '\n';        \
        }                                                                      \
    } while (0)

using Bytes = std::vector<Byte>;

Bytes ber_length(std::uint64_t length) {
    if (length < 0x80) {
        return {static_cast<Byte>(length)};
    }
    std::size_t count = 0;
    for (std::uint64_t value = length; value != 0; value >>= 8) {
        ++count;
    }
    Bytes result;
    result.push_back(static_cast<Byte>(0x80U | count));
    for (std::size_t i = count; i-- > 0;) {
        result.push_back(
            static_cast<Byte>((length >> (8U * i)) & 0xFFU));
    }
    return result;
}

Bytes concat_bytes(std::initializer_list<Bytes> parts) {
    Bytes result;
    std::size_t total = 0;
    for (const Bytes& part : parts) {
        total += part.size();
    }
    result.reserve(total);
    for (const Bytes& part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }
    return result;
}

Bytes klv(const Key& key, const Bytes& value) {
    return concat_bytes({Bytes(key.begin(), key.end()), ber_length(value.size()),
                         value});
}

Bytes klv_with_length_bytes(const Key& key, const Bytes& length_field,
                            const Bytes& value) {
    return concat_bytes(
        {Bytes(key.begin(), key.end()), length_field, value});
}

Bytes local_pair(std::uint16_t tag, const Bytes& value) {
    return concat_bytes({{static_cast<Byte>(tag >> 8),
                          static_cast<Byte>(tag & 0xFFU)},
                         ber_length(value.size()), value});
}

Key header_key(std::uint8_t status = 0x04) {
    return partition_pack_key(PartitionKind::Header,
                               static_cast<PartitionStatus>(status));
}

Key body_key(std::uint8_t status = 0x04) {
    return partition_pack_key(PartitionKind::Body,
                               static_cast<PartitionStatus>(status));
}

Key footer_key(std::uint8_t status = 0x04) {
    return partition_pack_key(PartitionKind::Footer,
                               static_cast<PartitionStatus>(status));
}

Key primer_key() {
    return make_key({0x06, 0x0E, 0x2B, 0x34, 0x02, 0x05, 0x01, 0x01,
                     0x0D, 0x01, 0x02, 0x01, 0x01, 0x01, 0x01, 0x00});
}

Key fill_key() {
    return make_key({0x06, 0x0E, 0x2B, 0x34, 0x01, 0x01, 0x01, 0x02,
                     0x03, 0x01, 0x02, 0x10, 0x01, 0x00, 0x00, 0x00});
}

Key rip_key() {
    return make_key({0x06, 0x0E, 0x2B, 0x34, 0x02, 0x05, 0x01, 0x01,
                     0x0D, 0x01, 0x02, 0x01, 0x01, 0x11, 0x01, 0x00});
}

Key preface_like_key() {
    return make_key({0x06, 0x0E, 0x2B, 0x34, 0x02, 0x53, 0x01, 0x01,
                     0x0D, 0x01, 0x01, 0x01, 0x01, 0x01, 0x2F, 0x00});
}

Key essence_key() {
    return make_key({0x06, 0x0E, 0x2B, 0x34, 0x01, 0x02, 0x01, 0x01,
                     0x0D, 0x01, 0x03, 0x01, 0x01, 0x00, 0x00, 0x00});
}

Key unknown_key() {
    return make_key({0x06, 0x0E, 0x2B, 0x34, 0x99, 0x88, 0x77, 0x66,
                     0x55, 0x44, 0x33, 0x22, 0x11, 0x00, 0x00, 0x01});
}

RecordingListener run_whole(const Bytes& stream,
                            const Config& config = Config{}) {
    RecordingListener listener;
    Parser parser(listener, config);
    parser.feed(std::span<const Byte>(stream.data(), stream.size()));
    parser.finish();
    return listener;
}

RecordingListener run_chunks(const Bytes& stream,
                             const std::vector<std::size_t>& sizes,
                             const Config& config = Config{}) {
    RecordingListener listener;
    Parser parser(listener, config);
    std::size_t offset = 0;
    for (std::size_t size : sizes) {
        if (offset >= stream.size()) {
            break;
        }
        const std::size_t take = std::min(size, stream.size() - offset);
        parser.feed(std::span<const Byte>(stream.data() + offset, take));
        offset += take;
    }
    if (offset < stream.size()) {
        parser.feed(std::span<const Byte>(stream.data() + offset,
                                          stream.size() - offset));
    }
    parser.finish();
    return listener;
}

std::vector<std::size_t> random_sizes(std::size_t total, unsigned seed,
                                       std::size_t maximum = 37) {
    std::mt19937 rng(seed);
    std::vector<std::size_t> sizes;
    std::size_t offset = 0;
    while (offset < total) {
        const std::size_t remaining = total - offset;
        const std::size_t upper = std::min(maximum, remaining);
        const std::size_t size = 1 + rng() % upper;
        sizes.push_back(size);
        offset += size;
    }
    return sizes;
}

void assert_same_trace(const RecordingListener& expected,
                       const RecordingListener& actual,
                       const std::string& label) {
    if (expected.events.size() != actual.events.size()) {
        std::cerr << label << ": event count " << expected.events.size()
                  << " != " << actual.events.size() << '\n';
        for (std::size_t i = 0; i < std::min(expected.events.size(),
                                            actual.events.size());
             ++i) {
            std::cerr << "  first difference at " << i << " expected type "
                      << static_cast<int>(expected.events[i].type)
                      << " actual type "
                      << static_cast<int>(actual.events[i].type)
                      << " offset " << actual.events[i].offset << '\n';
        }
        CHECK(false);
        return;
    }
    for (std::size_t i = 0; i < expected.events.size(); ++i) {
        if (expected.events[i] != actual.events[i]) {
            std::cerr << label << ": event mismatch at index " << i
                      << " type " << static_cast<int>(expected.events[i].type)
                      << " vs "
                      << static_cast<int>(actual.events[i].type)
                      << '\n';
            const RecordedEvent& a = expected.events[i];
            const RecordedEvent& b = actual.events[i];
            std::cerr << "  offset " << a.offset << " vs " << b.offset
                      << "; end " << a.end_offset << " vs " << b.end_offset
                      << "; length " << a.length << " vs " << b.length
                      << "; value_offset " << a.value_offset << " vs "
                      << b.value_offset << "; chunk " << a.chunk_index
                      << " vs " << b.chunk_index << "; data " << a.data.size()
                      << " vs " << b.data.size() << "; error "
                      << static_cast<int>(a.error.code) << "/"
                      << a.error.offset << " vs "
                      << static_cast<int>(b.error.code) << "/"
                      << b.error.offset << '\n';
            CHECK(false);
            return;
        }
    }
    CHECK(true);
}

const RecordedEvent* find_event(const RecordingListener& listener,
                                Event::Type type,
                                std::size_t occurrence = 0) {
    std::size_t seen = 0;
    for (const RecordedEvent& event : listener.events) {
        if (event.type == type) {
            if (seen == occurrence) {
                return &event;
            }
            ++seen;
        }
    }
    return nullptr;
}

std::vector<const RecordedEvent*> find_events(const RecordingListener& listener,
                                              Event::Type type) {
    std::vector<const RecordedEvent*> result;
    for (const RecordedEvent& event : listener.events) {
        if (event.type == type) {
            result.push_back(&event);
        }
    }
    return result;
}

Bytes pattern_bytes(std::size_t size, Byte seed = 1) {
    Bytes result(size);
    for (std::size_t i = 0; i < size; ++i) {
        result[i] = static_cast<Byte>((i * 31U + seed * 17U) & 0xFFU);
    }
    return result;
}

void test_empty_and_zero_length() {
    {
        RecordingListener listener = run_whole(Bytes{});
        CHECK_EQ(listener.events.size(), 2U);
        CHECK_EQ(listener.events[0].type, Event::Type::StreamStart);
        CHECK_EQ(listener.events[1].type, Event::Type::StreamEnd);
        CHECK_EQ(listener.events[1].length, 0U);
    }

    const Bytes stream = klv(unknown_key(), Bytes{});
    RecordingListener whole = run_whole(stream);
    const RecordedEvent* start = find_event(whole, Event::Type::ItemStart);
    const RecordedEvent* end = find_event(whole, Event::Type::ItemEnd);
    CHECK(start != nullptr);
    CHECK(end != nullptr);
    CHECK_EQ(start->length, 0U);
    CHECK_EQ(start->length_form, LengthForm::Short);
    CHECK(find_event(whole, Event::Type::PayloadChunk) == nullptr);
    CHECK(find_event(whole, Event::Type::Error) == nullptr);

    for (const auto& sizes : {std::vector<std::size_t>{1},
                              std::vector<std::size_t>{2},
                              std::vector<std::size_t>{3, 1, 4, 1, 5}}) {
        RecordingListener split = run_chunks(stream, sizes);
        assert_same_trace(whole, split, "zero-length split");
    }
}

void test_ber_forms_and_huge_declared_length() {
    const Bytes value_128 = pattern_bytes(128, 2);
    const Bytes stream_128 = klv_with_length_bytes(
        unknown_key(), ber_length(128), value_128);
    RecordingListener trace = run_whole(stream_128);
    const RecordedEvent* start = find_event(trace, Event::Type::ItemStart);
    CHECK(start != nullptr);
    CHECK_EQ(start->length, 128U);
    CHECK_EQ(start->length_form, LengthForm::Long);
    CHECK_EQ(start->length_field_size, 2U);
    const auto chunks = find_events(trace, Event::Type::PayloadChunk);
    CHECK_EQ(chunks.size(), 1U);
    CHECK_EQ(chunks.front()->data, value_128);

    const Bytes long_8 = {0x88, 0x01, 0x02, 0x03, 0x04,
                          0x05, 0x06, 0x07, 0x08};
    const Key huge_key = unknown_key();
    Bytes huge_header = Bytes(huge_key.begin(), huge_key.end());
    huge_header.insert(huge_header.end(), long_8.begin(), long_8.end());
    huge_header.push_back(0xAA);
    RecordingListener huge = run_whole(huge_header);
    const RecordedEvent* huge_start = find_event(huge, Event::Type::ItemStart);
    CHECK(huge_start != nullptr);
    if (huge_start != nullptr) {
        CHECK_EQ(huge_start->length,
                 UINT64_C(0x0102030405060708));
        CHECK_EQ(huge_start->length_field_size, 9U);
        const RecordedEvent* error = find_event(huge, Event::Type::Error);
        CHECK(error != nullptr);
        if (error != nullptr) {
            CHECK_EQ(error->error.code, ErrorCode::TruncatedValue);
            CHECK_EQ(error->error.offset, huge_start->value_offset);
        }
    }
}

void test_key_classification() {
    struct Expectation {
        Key key;
        ItemClass item;
        PartitionKind partition;
        PartitionStatus status;
    };

    const std::vector<Expectation> expectations = {
        {header_key(0x01), ItemClass::PartitionPack, PartitionKind::Header,
         PartitionStatus::OpenIncomplete},
        {header_key(0x04), ItemClass::PartitionPack, PartitionKind::Header,
         PartitionStatus::ClosedComplete},
        {body_key(0x02), ItemClass::PartitionPack, PartitionKind::Body,
         PartitionStatus::ClosedIncomplete},
        {footer_key(0x04), ItemClass::PartitionPack, PartitionKind::Footer,
         PartitionStatus::ClosedComplete},
        {partition_pack_key(PartitionKind::GenericStreamBody,
                            PartitionStatus::GenericStream),
         ItemClass::PartitionPack, PartitionKind::GenericStreamBody,
         PartitionStatus::GenericStream},
        {primer_key(), ItemClass::PrimerPack, PartitionKind::Unknown,
         PartitionStatus::Unknown},
        {fill_key(), ItemClass::FillItem, PartitionKind::Unknown,
         PartitionStatus::Unknown},
        {rip_key(), ItemClass::RandomIndexPack, PartitionKind::Unknown,
         PartitionStatus::Unknown},
        {preface_like_key(), ItemClass::LocalSet, PartitionKind::Unknown,
         PartitionStatus::Unknown},
        {essence_key(), ItemClass::EssenceElement, PartitionKind::Unknown,
         PartitionStatus::Unknown},
    };

    for (const Expectation& expected : expectations) {
        const Bytes stream = klv(expected.key, Bytes{});
        RecordingListener trace = run_whole(stream);
        const RecordedEvent* start = find_event(trace, Event::Type::ItemStart);
        CHECK(start != nullptr);
        if (start == nullptr) {
            continue;
        }
        CHECK_EQ(start->key, expected.key);
        CHECK_EQ(start->item, expected.item);
        CHECK_EQ(start->partition, expected.partition);
        CHECK_EQ(start->partition_status, expected.status);
    }
}

void test_local_tag_pairs_and_offsets() {
    const Bytes value4 = {0x01, 0x02, 0x03, 0x04};
    const Bytes uid16 = pattern_bytes(16, 9);
    const Bytes value128 = pattern_bytes(128, 11);

    const Bytes pair1 = local_pair(0x0001, value4);
    const Bytes pair2 = local_pair(0x3C0A, uid16);
    const Bytes pair3 = local_pair(0x0100, Bytes{});
    const Bytes pair4 = local_pair(0xFFFF, value128);
    const Bytes local_set = concat_bytes({pair1, pair2, pair3, pair4});
    const Bytes stream = klv(header_key(0x04), local_set);

    RecordingListener whole = run_whole(stream);
    const auto starts = find_events(whole, Event::Type::LocalTagStart);
    const auto ends = find_events(whole, Event::Type::LocalTagEnd);
    const auto values = find_events(whole, Event::Type::LocalValueChunk);
    CHECK_EQ(starts.size(), 4U);
    CHECK_EQ(ends.size(), 4U);
    CHECK_EQ(values.size(), 3U);

    CHECK_EQ(starts[0]->local_tag, 0x0001U);
    CHECK_EQ(starts[0]->length, 4U);
    CHECK_EQ(starts[0]->tag_offset, 18U);
    CHECK_EQ(starts[0]->value_offset, 21U);
    CHECK_EQ(values[0]->data, value4);
    CHECK_EQ(values[0]->offset, 21U);

    CHECK_EQ(starts[1]->local_tag, 0x3C0AU);
    CHECK_EQ(starts[1]->length, 16U);
    CHECK_EQ(starts[1]->tag_offset, 25U);
    CHECK_EQ(starts[1]->value_offset, 28U);
    CHECK_EQ(values[1]->data, uid16);

    CHECK_EQ(starts[2]->local_tag, 0x0100U);
    CHECK_EQ(starts[2]->length, 0U);
    CHECK_EQ(starts[2]->tag_offset, 44U);
    CHECK_EQ(starts[2]->value_offset, 47U);
    CHECK_EQ(ends[2]->length, 0U);

    CHECK_EQ(starts[3]->local_tag, 0xFFFFU);
    CHECK_EQ(starts[3]->length, 128U);
    CHECK_EQ(starts[3]->length_form, LengthForm::Long);
    CHECK_EQ(values[2]->data, value128);

    const std::vector<std::vector<std::size_t>> plans = {
        {1}, {2}, {3}, {7, 13, 17}, {64}, {1, 100, 3, 200}};
    for (const auto& plan : plans) {
        RecordingListener split = run_chunks(stream, plan);
        assert_same_trace(whole, split, "local pairs fixed splits");
    }
    for (unsigned seed = 1; seed <= 8; ++seed) {
        RecordingListener split =
            run_chunks(stream, random_sizes(stream.size(), seed, 11));
        assert_same_trace(whole, split, "local pairs random splits");
    }
}

void test_large_payload_canonical_blocks() {
    const Bytes payload = pattern_bytes(200000, 23);
    const Bytes stream = klv(essence_key(), payload);

    Config config;
    config.payload_block_size = 65536;
    RecordingListener whole = run_whole(stream, config);
    const auto chunks = find_events(whole, Event::Type::PayloadChunk);
    CHECK_EQ(chunks.size(), 4U);
    CHECK_EQ(chunks[0]->offset, 20U);
    CHECK_EQ(chunks[0]->length, 65536U);
    CHECK_EQ(chunks[1]->offset, 20U + 65536U);
    CHECK_EQ(chunks[2]->offset, 20U + 131072U);
    CHECK_EQ(chunks[3]->offset, 20U + 196608U);
    CHECK_EQ(chunks[3]->length, 3392U);

    Bytes reassembled;
    for (const RecordedEvent* chunk : chunks) {
        reassembled.insert(reassembled.end(), chunk->data.begin(),
                           chunk->data.end());
    }
    CHECK_EQ(reassembled, payload);

    for (unsigned seed = 1; seed <= 12; ++seed) {
        const auto plan = random_sizes(stream.size(), seed, 4096);
        RecordingListener split = run_chunks(stream, plan, config);
        assert_same_trace(whole, split, "large payload random split");
    }

    Config small_blocks;
    small_blocks.payload_block_size = 4096;
    RecordingListener small_whole = run_whole(stream, small_blocks);
    const auto small_chunks =
        find_events(small_whole, Event::Type::PayloadChunk);
    CHECK_EQ(small_chunks.size(), 49U);
    CHECK_EQ(small_chunks.front()->length, 4096U);
    CHECK_EQ(small_chunks.back()->length, 3392U);
    RecordingListener small_split =
        run_chunks(stream, random_sizes(stream.size(), 99, 17),
                   small_blocks);
    assert_same_trace(small_whole, small_split, "4KiB canonical blocks");
}

void test_composite_stream_chunk_equivalence() {
    const Bytes pair_value = pattern_bytes(32, 31);
    const Bytes local_set = local_pair(0x1234, pair_value);
    const Bytes partition = klv(header_key(0x04), local_set);
    const Bytes primer = klv(primer_key(), local_set);
    const Bytes fill = klv(fill_key(), Bytes(128, 0x5A));
    const Bytes rip = klv(rip_key(), pattern_bytes(96, 41));
    const Bytes essence = klv(essence_key(), pattern_bytes(130000, 43));

    Bytes indefinite_payload(100);
    for (std::size_t i = 0; i < indefinite_payload.size(); ++i) {
        indefinite_payload[i] = static_cast<Byte>((i % 250U) + 1U);
    }
    const Key indefinite_key = unknown_key();
    Bytes indefinite = concat_bytes(
        {Bytes(indefinite_key.begin(), indefinite_key.end()), {0x80},
         indefinite_payload, {0x00, 0x00}});

    const Bytes stream = concat_bytes(
        {partition, primer, fill, rip, essence, indefinite});

    RecordingListener whole = run_whole(stream);
    CHECK(find_event(whole, Event::Type::Error) == nullptr);
    CHECK(find_events(whole, Event::Type::ItemStart).size() == 6U);
    CHECK(find_events(whole, Event::Type::LocalTagStart).size() >= 2U);

    const std::vector<std::vector<std::size_t>> plans = {
        {1}, {2}, {3}, {5}, {64}, {4096}, {1, 2, 3, 4, 5, 8, 13}};
    for (const auto& plan : plans) {
        RecordingListener split = run_chunks(stream, plan);
        assert_same_trace(whole, split, "composite fixed split");
    }
    for (unsigned seed = 1; seed <= 16; ++seed) {
        RecordingListener split =
            run_chunks(stream, random_sizes(stream.size(), seed, 257));
        assert_same_trace(whole, split, "composite random split");
    }
}

void test_illegal_prefix_recovery() {
    const Bytes good = klv(header_key(0x01), Bytes{});
    Bytes stream = {0x00};
    stream.insert(stream.end(), good.begin(), good.end());

    RecordingListener whole = run_whole(stream);
    const RecordedEvent* error = find_event(whole, Event::Type::Error);
    const RecordedEvent* recovery =
        find_event(whole, Event::Type::Recovery);
    const RecordedEvent* partition =
        find_event(whole, Event::Type::ItemStart);
    CHECK(error != nullptr);
    CHECK(recovery != nullptr);
    CHECK(partition != nullptr);
    CHECK_EQ(error->error.code, ErrorCode::IllegalKeyPrefix);
    CHECK_EQ(error->error.offset, 0U);
    CHECK_EQ(recovery->offset, 1U);
    CHECK_EQ(partition->offset, 1U);
    CHECK_EQ(partition->item, ItemClass::PartitionPack);
    CHECK_EQ(partition->partition, PartitionKind::Header);

    for (unsigned seed = 1; seed <= 6; ++seed) {
        RecordingListener split =
            run_chunks(stream, random_sizes(stream.size(), seed, 5));
        assert_same_trace(whole, split, "illegal prefix recovery split");
    }
}

void test_length_out_of_range_recovery() {
    const Key bad_key = unknown_key();
    const Bytes good = klv(footer_key(0x04), Bytes{});
    Bytes stream = concat_bytes(
        {Bytes(bad_key.begin(), bad_key.end()), {0x89}, good});

    RecordingListener whole = run_whole(stream);
    const RecordedEvent* error = find_event(whole, Event::Type::Error);
    const RecordedEvent* recovery =
        find_event(whole, Event::Type::Recovery);
    const RecordedEvent* partition = find_event(whole, Event::Type::ItemStart);
    CHECK(error != nullptr);
    CHECK(recovery != nullptr);
    CHECK(partition != nullptr);
    CHECK_EQ(error->error.code, ErrorCode::LengthByteOutOfRange);
    CHECK_EQ(error->error.offset, 16U);
    CHECK_EQ(recovery->offset, 17U);
    CHECK_EQ(partition->partition, PartitionKind::Footer);

    for (unsigned seed = 1; seed <= 6; ++seed) {
        RecordingListener split =
            run_chunks(stream, random_sizes(stream.size(), seed, 4));
        assert_same_trace(whole, split, "length range recovery split");
    }
}

void test_local_length_mismatch_recovery() {
    const Bytes bad_value = concat_bytes(
        {Bytes{0x01, 0x00}, Bytes{0x7F}, Bytes{0x01, 0x02, 0x03, 0x04,
                                        0x05, 0x06, 0x07}});
    const Bytes bad_item = klv(primer_key(), bad_value);
    const Bytes good = klv(body_key(0x04), Bytes{});
    const Bytes stream = concat_bytes({bad_item, good});

    RecordingListener whole = run_whole(stream);
    const RecordedEvent* error = find_event(whole, Event::Type::Error);
    const RecordedEvent* recovery =
        find_event(whole, Event::Type::Recovery);
    const RecordedEvent* partition = find_event(whole, Event::Type::ItemStart);
    CHECK(error != nullptr);
    CHECK(recovery != nullptr);
    CHECK(partition != nullptr);
    CHECK_EQ(error->error.code, ErrorCode::LocalSetLengthMismatch);
    CHECK_EQ(error->error.offset, 19U);
    CHECK_EQ(error->error.detail_offset, 27U);
    CHECK_EQ(recovery->offset, 27U);
    const RecordedEvent* recovered_partition =
        find_event(whole, Event::Type::ItemStart, 1);
    CHECK(recovered_partition != nullptr);
    CHECK_EQ(recovered_partition->partition, PartitionKind::Body);

    for (unsigned seed = 1; seed <= 8; ++seed) {
        RecordingListener split =
            run_chunks(stream, random_sizes(stream.size(), seed, 3));
        assert_same_trace(whole, split, "local mismatch recovery split");
    }
}

void test_indefinite_unclosed_recovery_and_eoc() {
    const Bytes payload = {0xAA, 0xBB, 0xCC};
    const Bytes good = klv(header_key(0x03), Bytes{});
    const Key indefinite_key = unknown_key();
    Bytes unclosed_then_partition = concat_bytes(
        {Bytes(indefinite_key.begin(), indefinite_key.end()), {0x80}, payload,
         good});

    RecordingListener recovered = run_whole(unclosed_then_partition);
    const RecordedEvent* error =
        find_event(recovered, Event::Type::Error);
    const RecordedEvent* recovery =
        find_event(recovered, Event::Type::Recovery);
    const RecordedEvent* partition =
        find_event(recovered, Event::Type::ItemStart, 1);
    const RecordedEvent* payload_chunk =
        find_event(recovered, Event::Type::PayloadChunk);
    CHECK(error != nullptr);
    CHECK(recovery != nullptr);
    CHECK(partition != nullptr);
    CHECK(payload_chunk != nullptr);
    CHECK_EQ(error->error.code, ErrorCode::UnclosedIndefiniteBlock);
    CHECK_EQ(error->error.offset, 16U);
    CHECK_EQ(payload_chunk->data, payload);
    CHECK_EQ(partition->offset, 20U);

    for (unsigned seed = 1; seed <= 8; ++seed) {
        RecordingListener split = run_chunks(
            unclosed_then_partition, random_sizes(
                unclosed_then_partition.size(), seed, 2));
        assert_same_trace(recovered, split,
                          "indefinite recovery split");
    }

    Bytes closed = concat_bytes(
        {Bytes(indefinite_key.begin(), indefinite_key.end()), {0x80}, payload,
         {0x00, 0x00}});
    RecordingListener closed_trace = run_whole(closed);
    CHECK(find_event(closed_trace, Event::Type::Error) == nullptr);
    const auto chunks = find_events(closed_trace, Event::Type::PayloadChunk);
    CHECK_EQ(chunks.size(), 1U);
    CHECK_EQ(chunks.front()->data, payload);
    const RecordedEvent* item_end = find_event(closed_trace, Event::Type::ItemEnd);
    CHECK(item_end != nullptr);
    CHECK_EQ(item_end->offset, 20U);

    for (unsigned seed = 1; seed <= 6; ++seed) {
        RecordingListener split =
            run_chunks(closed, random_sizes(closed.size(), seed, 2));
        assert_same_trace(closed_trace, split, "indefinite EOC split");
    }

    RecordingListener eof_unclosed = run_whole(
        concat_bytes({Bytes(indefinite_key.begin(), indefinite_key.end()),
                      {0x80}, payload}));
    const RecordedEvent* eof_error =
        find_event(eof_unclosed, Event::Type::Error);
    CHECK(eof_error != nullptr);
    CHECK_EQ(eof_error->error.code, ErrorCode::UnclosedIndefiniteBlock);
    CHECK_EQ(eof_error->error.offset, 16U);
    CHECK_EQ(eof_error->error.detail_offset, 20U);
}

void test_truncation_and_recovery_disabled() {
    const Bytes full = klv(
        header_key(0x04), local_pair(0x0001, pattern_bytes(20, 5)));
    for (std::size_t cut = 1; cut < full.size(); ++cut) {
        Bytes prefix(full.begin(), full.begin() + static_cast<long>(cut));
        RecordingListener trace = run_whole(prefix);
        CHECK(trace.events.size() >= 2U);
        if (cut < full.size()) {
            const RecordedEvent* error =
                find_event(trace, Event::Type::Error);
            CHECK(error != nullptr);
            if (error != nullptr) {
                CHECK(error->error.code != ErrorCode::None);
                CHECK(error->error.offset <= cut);
            }
        }
    }

    Config no_recovery;
    no_recovery.recover_at_partition = false;
    const Bytes good = klv(header_key(0x04), Bytes{});
    Bytes bad = {0x00};
    bad.insert(bad.end(), good.begin(), good.end());
    RecordingListener trace = run_whole(bad, no_recovery);
    CHECK(find_event(trace, Event::Type::Error) != nullptr);
    CHECK(find_event(trace, Event::Type::Recovery) == nullptr);
    CHECK(find_event(trace, Event::Type::ItemStart) == nullptr);
}

void test_configured_local_key() {
    const Key custom = make_key({0x06, 0x0E, 0x2B, 0x34, 0x12, 0x34,
                                 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0,
                                 0x11, 0x22, 0x33, 0x44});
    const Bytes stream = klv(custom, local_pair(0x4242, {0xDE, 0xAD}));

    Config default_config;
    RecordingListener default_trace = run_whole(stream, default_config);
    CHECK(find_event(default_trace, Event::Type::LocalTagStart) == nullptr);

    Config custom_config;
    custom_config.local_set_keys.push_back(custom);
    RecordingListener custom_trace = run_whole(stream, custom_config);
    const RecordedEvent* tag =
        find_event(custom_trace, Event::Type::LocalTagStart);
    CHECK(tag != nullptr);
    CHECK_EQ(tag->local_tag, 0x4242U);
}

void test_decode_file_convenience() {
    const Bytes stream = klv(
        header_key(0x04), local_pair(0x0001, Bytes{0x01, 0x02, 0x03, 0x04}));
    const std::filesystem::path path = "mxf_klv_decode_test.bin";

    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        CHECK(output.good());
        output.write(reinterpret_cast<const char*>(stream.data()),
                     static_cast<std::streamsize>(stream.size()));
    }

    RecordingListener listener;
    const std::error_code error = decode_file(path, listener);
    CHECK(!error);
    CHECK(find_event(listener, Event::Type::Error) == nullptr);
    CHECK(find_event(listener, Event::Type::ItemStart) != nullptr);
    CHECK_EQ(find_events(listener, Event::Type::LocalTagStart).size(), 1U);

    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);
}

} // namespace

int main() {
    test_empty_and_zero_length();
    test_ber_forms_and_huge_declared_length();
    test_key_classification();
    test_local_tag_pairs_and_offsets();
    test_large_payload_canonical_blocks();
    test_composite_stream_chunk_equivalence();
    test_illegal_prefix_recovery();
    test_length_out_of_range_recovery();
    test_local_length_mismatch_recovery();
    test_indefinite_unclosed_recovery_and_eoc();
    test_truncation_and_recovery_disabled();
    test_configured_local_key();
    test_decode_file_convenience();

    std::cout << "mxf_klv tests: " << g_checks << " checks, "
              << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
