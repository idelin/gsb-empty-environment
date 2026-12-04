#include "scion_epic/scion_epic.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

using scion_epic::Block;
using scion_epic::HopField;
using scion_epic::InfoField;
using scion_epic::Key;
using scion_epic::Mac4;
using scion_epic::Packet;
using scion_epic::Result;

int failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  "       \
                      << #condition << "\n";                                   \
            ++failures;                                                        \
        }                                                                      \
    } while (false)

Key key_from_byte(std::uint8_t seed) {
    Key key{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<std::uint8_t>(seed + i * 17U);
    }
    return key;
}

Key key_from_hex(const char* hex) {
    Key key{};
    auto nibble = [](char c) -> std::uint8_t {
        if (c >= '0' && c <= '9') {
            return static_cast<std::uint8_t>(c - '0');
        }
        if (c >= 'a' && c <= 'f') {
            return static_cast<std::uint8_t>(c - 'a' + 10);
        }
        return static_cast<std::uint8_t>(c - 'A' + 10);
    };
    for (std::size_t i = 0; i < 16; ++i) {
        key[i] = static_cast<std::uint8_t>((nibble(hex[i * 2]) << 4U) |
                                           nibble(hex[i * 2 + 1]));
    }
    return key;
}

std::vector<std::uint8_t> hex_to_bytes(const char* hex) {
    std::vector<std::uint8_t> bytes;
    auto nibble = [](char c) -> std::uint8_t {
        if (c >= '0' && c <= '9') {
            return static_cast<std::uint8_t>(c - '0');
        }
        return static_cast<std::uint8_t>(c - 'a' + 10);
    };
    for (std::size_t i = 0; hex[i] != '\0' && hex[i + 1] != '\0'; i += 2) {
        bytes.push_back(static_cast<std::uint8_t>((nibble(hex[i]) << 4U) |
                                                  nibble(hex[i + 1])));
    }
    return bytes;
}

bool bytes_equal(const std::uint8_t* actual, const char* expected_hex,
                 std::size_t size) {
    const auto expected = hex_to_bytes(expected_hex);
    if (expected.size() != size) {
        return false;
    }
    return std::memcmp(actual, expected.data(), size) == 0;
}

bool bytes_equal(const Block& actual, const char* expected_hex) {
    return bytes_equal(actual.data(), expected_hex, actual.size());
}

struct HopSpec {
    Key key;
    std::uint16_t ingress = 0;
    std::uint16_t egress = 0;
    std::uint8_t exp_time = 64;
};

struct SegmentSpec {
    std::uint16_t initial_seg_id = 0;
    std::uint8_t flags = 0x01;
    std::uint32_t timestamp = 0;
    std::vector<HopSpec> hops;
};

struct BuiltPath {
    Packet packet;
    std::vector<Key> keys;
};

std::size_t segment_start(const std::vector<SegmentSpec>& segments,
                          std::size_t segment) {
    std::size_t start = 0;
    for (std::size_t i = 0; i < segment; ++i) {
        start += segments[i].hops.size();
    }
    return start;
}

BuiltPath build_path(const std::vector<SegmentSpec>& segments,
                     std::size_t current_global_hop, std::uint32_t now,
                     bool epic, const Key& phvf_key, const Key& lhvf_key,
                     scion_epic::HopMacAlgorithm algorithm =
                         scion_epic::HopMacAlgorithm::Aes128Cmac) {
    BuiltPath built;
    Packet& packet = built.packet;
    packet.common.version = 0;
    packet.common.traffic_class = 0;
    packet.common.flow_id = 7;
    packet.common.next_header = 17;
    packet.common.path_type = epic ? scion_epic::kPathTypeEpic
                                   : scion_epic::kPathTypeScion;
    packet.common.dst_type = 1;
    packet.common.src_type = 1;
    packet.address.dst_isd = 2;
    packet.address.dst_as = 0x1234;
    packet.address.src_isd = 1;
    packet.address.src_as = 0xff00'0000'0110ULL;
    packet.address.dst_host = {10, 0, 0, 2};
    packet.address.src_host = {10, 0, 0, 1};
    packet.payload = {1, 2, 3, 4, 5, 6, 7, 8};
    packet.common.payload_length =
        static_cast<std::uint16_t>(packet.payload.size());

    std::vector<std::uint16_t> effective_at_current(segments.size(), 0);
    std::vector<std::uint16_t> final_seg_ids(segments.size(), 0);
    std::size_t current_segment = 0;
    std::size_t current_in_segment = 0;
    std::size_t offset = 0;
    for (std::size_t s = 0; s < segments.size(); ++s) {
        if (current_global_hop >= offset &&
            current_global_hop < offset + segments[s].hops.size()) {
            current_segment = s;
            current_in_segment = current_global_hop - offset;
        }
        offset += segments[s].hops.size();
    }

    offset = 0;
    for (std::size_t s = 0; s < segments.size(); ++s) {
        const SegmentSpec& spec = segments[s];
        InfoField info;
        info.flags = spec.flags;
        info.timestamp = spec.timestamp == 0 ? now : spec.timestamp;
        info.seg_id = spec.initial_seg_id;
        packet.info_fields.push_back(info);

        std::uint16_t accumulator = spec.initial_seg_id;
        for (std::size_t i = 0; i < spec.hops.size(); ++i) {
            const HopSpec& hs = spec.hops[i];
            HopField hop;
            hop.flags = 0;
            hop.exp_time = hs.exp_time;
            hop.cons_ingress = hs.ingress;
            hop.cons_egress = hs.egress;
            hop.mac = scion_epic::calculate_hop_mac_using(
                algorithm, hs.key, info, hop, accumulator);
            packet.hop_fields.push_back(hop);
            built.keys.push_back(hs.key);
            accumulator = scion_epic::advance_seg_id(accumulator, hop.mac);
        }
        final_seg_ids[s] = accumulator;

        std::uint16_t at_current = spec.initial_seg_id;
        if (s == current_segment) {
            for (std::size_t i = 0; i < current_in_segment; ++i) {
                at_current = scion_epic::advance_seg_id(
                    at_current,
                    packet.hop_fields[segment_start(segments, s) + i].mac);
            }
        }
        effective_at_current[s] = at_current;
        offset += spec.hops.size();
    }

    for (std::size_t s = 0; s < segments.size(); ++s) {
        if (s < current_segment) {
            packet.info_fields[s].seg_id = final_seg_ids[s];
        } else if (s == current_segment) {
            packet.info_fields[s].seg_id = effective_at_current[s];
        } else {
            packet.info_fields[s].seg_id = segments[s].initial_seg_id;
        }
        packet.path.seg_len[s] =
            static_cast<std::uint8_t>(segments[s].hops.size());
    }
    packet.path.curr_inf = static_cast<std::uint8_t>(current_segment);
    packet.path.curr_hf = static_cast<std::uint8_t>(current_global_hop);

    if (epic) {
        scion_epic::EpicHeader header;
        header.epic_ts = 3;
        header.counter = 0xabcdef01U;
        packet.epic = header;
        packet.epic->phvf =
            scion_epic::calculate_phvf(phvf_key, packet, *packet.epic);
        packet.epic->lhvf =
            scion_epic::calculate_lhvf(lhvf_key, packet, *packet.epic);
    }
    return built;
}

std::vector<SegmentSpec> three_segment_path(std::uint32_t now,
                                             std::uint8_t exp_time = 64) {
    return {
        SegmentSpec{0x1001, 0x01, now,
                    {{key_from_byte(1), 10, 20, exp_time},
                     {key_from_byte(2), 21, 22, exp_time}}},
        SegmentSpec{0x2002, 0x01, now,
                    {{key_from_byte(3), 31, 32, exp_time},
                     {key_from_byte(4), 41, 42, exp_time}}},
        SegmentSpec{0x3003, 0x00, now,
                    {{key_from_byte(5), 51, 52, exp_time},
                     {key_from_byte(6), 61, 62, exp_time}}},
    };
}

void test_aes_vectors() {
    const Key key = key_from_hex("000102030405060708090a0b0c0d0e0f");
    Block plain{};
    const auto plain_bytes = hex_to_bytes("00112233445566778899aabbccddeeff");
    std::copy(plain_bytes.begin(), plain_bytes.end(), plain.begin());
    scion_epic::Aes128 aes(key);
    const Block cipher = aes.encrypt_block(plain);
    CHECK(bytes_equal(cipher, "69c4e0d86a7b0430d8cdb78070b4c55a"));
}

void test_cmac_vectors() {
    const Key key = key_from_hex("2b7e151628aed2a6abf7158809cf4f3c");
    const Block empty =
        scion_epic::aes128_cmac(key, nullptr, 0);
    CHECK(bytes_equal(empty, "bb1d6929e95937287fa37d129b756746"));

    const std::vector<std::uint8_t> msg16 =
        hex_to_bytes("6bc1bee22e409f96e93d7e117393172a");
    const Block mac16 =
        scion_epic::aes128_cmac(key, msg16.data(), msg16.size());
    CHECK(bytes_equal(mac16, "070a16b46b4d4144f79bdd9dd04a287c"));

    const std::vector<std::uint8_t> msg40 = hex_to_bytes(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411");
    const Block mac40 =
        scion_epic::aes128_cmac(key, msg40.data(), msg40.size());
    CHECK(bytes_equal(mac40, "dfa66747de9ae63030ca32611497c827"));

    const std::vector<std::uint8_t> msg64 = hex_to_bytes(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710");
    const Block mac64 =
        scion_epic::aes128_cmac(key, msg64.data(), msg64.size());
    CHECK(bytes_equal(mac64, "51f0bebf7e3b9d92fc49741779363cfe"));

    const Block cbc =
        scion_epic::aes128_cbc_mac(key, msg16.data(), msg16.size());
    CHECK(bytes_equal(cbc, "3ad77bb40d7a3660a89ecaf32466ef97"));
}

void test_parse_round_trip() {
    const std::uint32_t now = 1770000000U;
    auto path = build_path(three_segment_path(now), 5, now, true,
                           key_from_byte(5), key_from_byte(6));
    auto serialized = path.packet.serialize();
    CHECK(serialized.ok());
    auto parsed = scion_epic::parse_scion_packet(
        scion_epic::ByteSpan(serialized.value().data(),
                             serialized.value().size()));
    CHECK(parsed.ok());
    if (parsed.ok()) {
        CHECK(parsed.value().is_epic());
        CHECK(parsed.value().info_fields.size() == 3);
        CHECK(parsed.value().hop_fields.size() == 6);
        CHECK(parsed.value().path.curr_inf == 2);
        CHECK(parsed.value().path.curr_hf == 5);
        CHECK(parsed.value().epic->phvf == path.packet.epic->phvf);
        CHECK(parsed.value().epic->lhvf == path.packet.epic->lhvf);
    }
}

void test_parsed_epic_packet_validates() {
    const std::uint32_t now = 1770000000U;
    auto path = build_path(three_segment_path(now), 5, now, true,
                           key_from_byte(5), key_from_byte(6));
    auto serialized = path.packet.serialize();
    CHECK(serialized.ok());
    auto parsed = scion_epic::parse_scion_packet(
        scion_epic::ByteSpan(serialized.value().data(),
                             serialized.value().size()));
    CHECK(parsed.ok());
    if (!parsed.ok()) {
        return;
    }
    scion_epic::RouterConfig config;
    config.forwarding_key = key_from_byte(6);
    config.has_forwarding_key = true;
    config.now_unix = now;
    config.expected_ingress_interface = 62;
    config.epic_hop_key = key_from_byte(5);
    config.epic_destination_key = key_from_byte(6);
    scion_epic::ReplayFilter replay;
    auto result = scion_epic::validate_at_router(parsed.value(), config,
                                                 &replay);
    CHECK(result.ok());
    if (result.ok()) {
        CHECK(result.value().lhvf_checked);
    }
}

void test_valid_multisegment_path_at_every_hop() {
    const std::uint32_t now = 1770000000U;
    const auto segments = three_segment_path(now);
    for (std::size_t hop = 0; hop < 6; ++hop) {
        auto path = build_path(segments, hop, now, false,
                               Key{}, Key{});
        const SegmentSpec& segment = segments[hop / 2];
        const HopSpec& hs = segment.hops[hop % 2];
        scion_epic::RouterConfig config;
        config.forwarding_key = hs.key;
        config.has_forwarding_key = true;
        config.now_unix = now;
        config.expected_ingress_interface =
            (segment.flags & 0x01U) != 0 ? hs.ingress : hs.egress;
        auto result = scion_epic::validate_at_router(path.packet, config);
        CHECK(result.ok());
    }

    auto source = build_path(segments, 0, now, false,
                             Key{}, Key{});
    auto chain = scion_epic::verify_path_chain(source.packet, source.keys,
                                               now, true);
    CHECK(chain.ok());
    if (chain.ok()) {
        CHECK(chain.value().entries.size() == 6);
    }
}

void test_forwarding_walk_updates_segid() {
    const std::uint32_t now = 1770000000U;
    const auto segments = three_segment_path(now);
    auto path = build_path(segments, 0, now, false, Key{}, Key{});

    for (std::size_t hop = 0; hop < 6; ++hop) {
        const SegmentSpec& segment = segments[hop / 2];
        const HopSpec& hs = segment.hops[hop % 2];
        scion_epic::RouterConfig config;
        config.forwarding_key = hs.key;
        config.has_forwarding_key = true;
        config.now_unix = now;
        config.expected_ingress_interface =
            (segment.flags & 0x01U) != 0 ? hs.ingress : hs.egress;

        auto valid = scion_epic::validate_at_router(path.packet, config);
        CHECK(valid.ok());
        if (hop + 1U == 6U) {
            break;
        }
        auto advanced = scion_epic::advance_to_next_hop(path.packet);
        CHECK(advanced.ok());
        if (advanced.ok()) {
            CHECK(advanced.value());
        }
    }

    auto final_advance = scion_epic::advance_to_next_hop(path.packet);
    CHECK(final_advance.ok());
    if (final_advance.ok()) {
        CHECK(!final_advance.value());
    }
    auto chain = scion_epic::verify_path_chain(path.packet, path.keys,
                                               now, true);
    CHECK(chain.ok());
}

void test_cbc_mac_chain() {
    const std::uint32_t now = 1770000000U;
    const auto segments = three_segment_path(now);
    auto path = build_path(segments, 0, now, false, Key{}, Key{},
                           scion_epic::HopMacAlgorithm::Aes128CbcMac);
    auto chain = scion_epic::verify_path_chain(
        path.packet, path.keys, now, true,
        scion_epic::HopMacAlgorithm::Aes128CbcMac);
    CHECK(chain.ok());

    scion_epic::RouterConfig config;
    config.forwarding_key = key_from_byte(1);
    config.has_forwarding_key = true;
    config.now_unix = now;
    config.hop_mac_algorithm = scion_epic::HopMacAlgorithm::Aes128CbcMac;
    auto valid = scion_epic::validate_at_router(path.packet, config);
    CHECK(valid.ok());

    config.hop_mac_algorithm = scion_epic::HopMacAlgorithm::Aes128Cmac;
    auto mismatch = scion_epic::validate_at_router(path.packet, config);
    CHECK(!mismatch.ok());
    CHECK(mismatch.error().code == scion_epic::ErrorCode::HopMacMismatch);
}

void test_mac_and_chain_tampering() {
    const std::uint32_t now = 1770000000U;
    auto path = build_path(three_segment_path(now), 3, now, false,
                           Key{}, Key{});
    scion_epic::RouterConfig config;
    config.forwarding_key = key_from_byte(4);
    config.has_forwarding_key = true;
    config.now_unix = now;
    config.expected_ingress_interface = 41;

    Packet tampered = path.packet;
    tampered.hop_fields[3].mac[3] ^= 0x80U;
    auto bad_mac = scion_epic::validate_at_router(tampered, config);
    CHECK(!bad_mac.ok());
    CHECK(bad_mac.error().code == scion_epic::ErrorCode::HopMacMismatch);

    Packet reordered = path.packet;
    std::swap(reordered.hop_fields[2], reordered.hop_fields[3]);
    scion_epic::RouterConfig reorder_config = config;
    reorder_config.expected_ingress_interface =
        reordered.hop_fields[path.packet.path.curr_hf].cons_ingress;
    auto bad_order =
        scion_epic::validate_at_router(reordered, reorder_config);
    CHECK(!bad_order.ok());
    CHECK(bad_order.error().code == scion_epic::ErrorCode::HopMacMismatch);

    auto other = build_path(three_segment_path(now), 3, now, false,
                            Key{}, Key{});
    other.packet.hop_fields[3].cons_ingress = 999;
    other.packet.hop_fields[3].cons_egress = 998;
    other.packet.hop_fields[3].mac = scion_epic::calculate_hop_mac(
        key_from_byte(99), path.packet.info_fields[1],
        other.packet.hop_fields[3], path.packet.info_fields[1].seg_id);
    Packet spliced = path.packet;
    spliced.hop_fields[3] = other.packet.hop_fields[3];
    scion_epic::RouterConfig splice_config = config;
    splice_config.expected_ingress_interface = 999;
    auto bad_splice = scion_epic::validate_at_router(spliced, splice_config);
    CHECK(!bad_splice.ok());
    CHECK(bad_splice.error().code == scion_epic::ErrorCode::HopMacMismatch);

    auto full = build_path(three_segment_path(now), 0, now, false,
                           Key{}, Key{});
    full.packet.hop_fields[4].mac[5] ^= 0x01U;
    auto bad_chain = scion_epic::verify_path_chain(full.packet, full.keys,
                                                   now, true);
    CHECK(!bad_chain.ok());
    CHECK(bad_chain.error().code == scion_epic::ErrorCode::HopMacMismatch);
}

void test_expiry_future_and_interface() {
    const std::uint32_t now = 1770000000U;
    auto expired = build_path(three_segment_path(now - 1000, 1), 0,
                              now, false, Key{}, Key{});
    scion_epic::RouterConfig config;
    config.forwarding_key = key_from_byte(1);
    config.has_forwarding_key = true;
    config.now_unix = now;
    auto expired_result =
        scion_epic::validate_at_router(expired.packet, config);
    CHECK(!expired_result.ok());
    CHECK(expired_result.error().code == scion_epic::ErrorCode::HopExpired);

    auto future = build_path(three_segment_path(now + 1000), 0, now,
                             false, Key{}, Key{});
    auto future_result =
        scion_epic::validate_at_router(future.packet, config);
    CHECK(!future_result.ok());
    CHECK(future_result.error().code ==
          scion_epic::ErrorCode::PathTimestampInFuture);

    auto wrong_interface =
        build_path(three_segment_path(now), 0, now, false, Key{}, Key{});
    config.expected_ingress_interface = 77;
    auto interface_result =
        scion_epic::validate_at_router(wrong_interface.packet, config);
    CHECK(!interface_result.ok());
    CHECK(interface_result.error().code ==
          scion_epic::ErrorCode::InterfaceMismatch);

    auto zero_interface =
        build_path(three_segment_path(now), 0, now, false, Key{}, Key{});
    zero_interface.packet.hop_fields[0].cons_ingress = 0;
    zero_interface.packet.hop_fields[0].mac =
        scion_epic::calculate_hop_mac(key_from_byte(1),
                                      zero_interface.packet.info_fields[0],
                                      zero_interface.packet.hop_fields[0],
                                      zero_interface.packet.info_fields[0].seg_id);
    config.expected_ingress_interface = 0;
    auto zero_result =
        scion_epic::validate_at_router(zero_interface.packet, config);
    CHECK(!zero_result.ok());
    CHECK(zero_result.error().code ==
          scion_epic::ErrorCode::InterfaceMismatch);
}

void test_epic_factors_and_replay() {
    const std::uint32_t now = 1770000000U;
    auto penultimate = build_path(
        three_segment_path(now), 4, now, true, key_from_byte(5),
        key_from_byte(6));
    scion_epic::RouterConfig config;
    config.forwarding_key = key_from_byte(5);
    config.has_forwarding_key = true;
    config.now_unix = now;
    config.expected_ingress_interface = 52;
    config.epic_hop_key = key_from_byte(5);
    config.epic_destination_key = key_from_byte(6);

    auto valid = scion_epic::validate_at_router(penultimate.packet, config);
    CHECK(valid.ok());
    if (valid.ok()) {
        CHECK(valid.value().phvf_checked);
        CHECK(!valid.value().lhvf_checked);
    }

    Packet bad_phvf = penultimate.packet;
    bad_phvf.epic->phvf[1] ^= 0x40U;
    auto bad_phvf_result = scion_epic::validate_at_router(bad_phvf, config);
    CHECK(!bad_phvf_result.ok());
    CHECK(bad_phvf_result.error().code == scion_epic::ErrorCode::HvfMismatch);

    auto last = build_path(three_segment_path(now), 5, now, true,
                           key_from_byte(5), key_from_byte(6));
    config.forwarding_key = key_from_byte(6);
    config.expected_ingress_interface = 62;
    scion_epic::ReplayFilter replay(32, 8);
    auto first = scion_epic::validate_at_router(last.packet, config, &replay);
    CHECK(first.ok());
    if (first.ok()) {
        CHECK(first.value().lhvf_checked);
    }
    auto duplicate = scion_epic::validate_at_router(last.packet, config, &replay);
    CHECK(!duplicate.ok());
    CHECK(duplicate.error().code == scion_epic::ErrorCode::ReplayDetected);

    Packet bad_lhvf = last.packet;
    bad_lhvf.epic->lhvf[0] ^= 0x01U;
    scion_epic::ReplayFilter fresh;
    auto bad_lhvf_result =
        scion_epic::validate_at_router(bad_lhvf, config, &fresh);
    CHECK(!bad_lhvf_result.ok());
    CHECK(bad_lhvf_result.error().code == scion_epic::ErrorCode::LhvfMismatch);
    CHECK(fresh.size() == 0);
}

void test_epic_timestamp() {
    const std::uint32_t now = 1770000000U;
    auto old = build_path(three_segment_path(now - 10), 5, now - 10, true,
                          key_from_byte(5), key_from_byte(6));
    scion_epic::RouterConfig config;
    config.forwarding_key = key_from_byte(6);
    config.has_forwarding_key = true;
    config.now_unix = now;
    config.epic_hop_key = key_from_byte(5);
    config.epic_destination_key = key_from_byte(6);
    auto result = scion_epic::validate_at_router(old.packet, config);
    CHECK(!result.ok());
    CHECK(result.error().code == scion_epic::ErrorCode::EpicTimestampExpired);
}

void test_malformed_headers() {
    const std::uint32_t now = 1770000000U;
    auto path = build_path(three_segment_path(now), 0, now, false,
                           Key{}, Key{});
    auto serialized = path.packet.serialize();
    CHECK(serialized.ok());
    std::vector<std::uint8_t> bytes = serialized.value();

    for (std::size_t cut = 0; cut < scion_epic::kCommonHeaderSize + 4; ++cut) {
        auto truncated = scion_epic::parse_scion_packet(
            scion_epic::ByteSpan(bytes.data(), cut));
        CHECK(!truncated.ok());
    }

    std::vector<std::uint8_t> bad_len = bytes;
    bad_len[5] = static_cast<std::uint8_t>(bad_len[5] + 1U);
    auto bad = scion_epic::parse_scion_packet(
        scion_epic::ByteSpan(bad_len.data(), bad_len.size()));
    CHECK(!bad.ok());

    std::vector<std::uint8_t> bad_path_type = bytes;
    bad_path_type[8] = 2;
    auto unsupported = scion_epic::parse_scion_packet(
        scion_epic::ByteSpan(bad_path_type.data(), bad_path_type.size()));
    CHECK(!unsupported.ok());
    CHECK(unsupported.error().code == scion_epic::ErrorCode::UnsupportedPathType);
}

}  // namespace

int main() {
    test_aes_vectors();
    test_cmac_vectors();
    test_parse_round_trip();
    test_parsed_epic_packet_validates();
    test_valid_multisegment_path_at_every_hop();
    test_forwarding_walk_updates_segid();
    test_cbc_mac_chain();
    test_mac_and_chain_tampering();
    test_expiry_future_and_interface();
    test_epic_factors_and_replay();
    test_epic_timestamp();
    test_malformed_headers();

    if (failures == 0) {
        std::cout << "all SCION EPIC tests passed\n";
        return 0;
    }
    std::cerr << failures << " test assertion(s) failed\n";
    return 1;
}
