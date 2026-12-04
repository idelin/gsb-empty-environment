#include <cstring>
#include "test_framework.hpp"
#include "wapi/wai.hpp"

using namespace wapi;

namespace {

Bytes makeWaiFrame(WaiType type,
                   WaiSubtype subtype,
                   uint16_t packetSeq,
                   uint16_t fragSeq,
                   bool more,
                   const WaiBinding& binding,
                   const Bytes& extra) {
    WaiHeader hdr;
    hdr.type = type;
    hdr.subtype = subtype;
    hdr.packetSequence = packetSeq;
    hdr.fragmentSequence = fragSeq;
    hdr.moreFragments = more;

    Bytes frame(kWaiHeaderSize + kWaiBindingSize + extra.size());
    encodeWaiHeader(hdr, frame.data());
    std::memcpy(frame.data() + kWaiHeaderSize, binding.challenge.data(),
                kChallengeSize);
    std::memcpy(frame.data() + kWaiHeaderSize + kChallengeSize,
                binding.keyId.data(), kKeyIdSize);
    std::memcpy(frame.data() + kWaiHeaderSize + kWaiBindingSize,
                extra.data(), extra.size());
    return frame;
}

WaiBinding makeBinding(uint8_t seed) {
    WaiBinding b;
    for (std::size_t i = 0; i < kChallengeSize; ++i)
        b.challenge[i] = uint8_t(seed + i);
    for (std::size_t i = 0; i < kKeyIdSize; ++i)
        b.keyId[i] = uint8_t(0xA0 + seed + i);
    return b;
}

}  // namespace

WAPI_TEST(wai_reassembles_ordered_fragments) {
    WaiReassembler reasm;
    const auto binding = makeBinding(0x10);
    WaiMessage msg;

    auto f0 = makeWaiFrame(WaiType::kUnicast, WaiSubtype::kAuthActivation,
                           100, 0, true, binding, {0x01, 0x02});
    auto f1 = makeWaiFrame(WaiType::kUnicast, WaiSubtype::kAuthActivation,
                           100, 1, true, binding, {0x03, 0x04});
    auto f2 = makeWaiFrame(WaiType::kUnicast, WaiSubtype::kAuthActivation,
                           100, 2, false, binding, {0x05});

    CHECK_STATUS(reasm.ingest(f0.data(), f0.size(), msg), Status::kOk);
    CHECK(reasm.pendingCount() == 1);
    CHECK_STATUS(reasm.ingest(f1.data(), f1.size(), msg), Status::kOk);
    CHECK_STATUS(reasm.ingest(f2.data(), f2.size(), msg), Status::kOk);
    CHECK_EQ(msg.header.subtype, WaiSubtype::kAuthActivation);
    // Three binding prefixes (32 bytes each) plus the 5 trailing bytes.
    CHECK_EQ(msg.payload.size(), 3u * kWaiBindingSize + 5u);
    CHECK(msg.payload.back() == 0x05);
}

WAPI_TEST(wai_single_unfragmented_message) {
    WaiReassembler reasm;
    const auto binding = makeBinding(0x01);
    WaiMessage msg;
    auto activation = makeWaiFrame(WaiType::kUnicast,
                                   WaiSubtype::kAuthActivation,
                                   1, 0, false, binding, {0x00});
    CHECK_STATUS(reasm.ingest(activation.data(), activation.size(), msg),
                 Status::kOk);

    auto frame = makeWaiFrame(WaiType::kUnicast,
                              WaiSubtype::kAccessAuthRequest,
                              2, 0, false, binding, {0xAA});
    CHECK_STATUS(reasm.ingest(frame.data(), frame.size(), msg), Status::kOk);
    CHECK_EQ(msg.payload.size(), kWaiBindingSize + 1u);
}

WAPI_TEST(wai_rejects_overlapping_and_gap_fragments) {
    WaiReassembler reasm;
    const auto binding = makeBinding(0x20);
    WaiMessage msg;

    // Packet sequence 1: a completed activation establishes the initial phase.
    auto activate = makeWaiFrame(WaiType::kUnicast, WaiSubtype::kAuthActivation,
                                 1, 0, false, binding, {0x00});
    CHECK_STATUS(reasm.ingest(activate.data(), activate.size(), msg), Status::kOk);

    auto f0 = makeWaiFrame(WaiType::kUnicast, WaiSubtype::kAccessAuthRequest,
                           2, 0, true, binding, {0x10});
    auto f0dup = makeWaiFrame(WaiType::kUnicast, WaiSubtype::kAccessAuthRequest,
                              2, 0, true, binding, {0x10});
    auto f2 = makeWaiFrame(WaiType::kUnicast, WaiSubtype::kAccessAuthRequest,
                           2, 2, false, binding, {0x12});

    CHECK_STATUS(reasm.ingest(f0.data(), f0.size(), msg), Status::kOk);
    // Duplicate / overlapping fragment sequence.
    CHECK_STATUS(reasm.ingest(f0dup.data(), f0dup.size(), msg),
                 Status::kOverlapFragment);
    // Gap: fragment 1 missing, fragment 2 arrives.
    CHECK_STATUS(reasm.ingest(f2.data(), f2.size(), msg),
                 Status::kOutOfOrderFragment);
}

WAPI_TEST(wai_rejects_binding_mismatch_across_fragments) {
    WaiReassembler reasm;
    const auto b0 = makeBinding(0x30);
    auto b1 = makeBinding(0x31);  // different challenge / key id
    WaiMessage msg;

    auto f0 = makeWaiFrame(WaiType::kUnicast, WaiSubtype::kAuthActivation,
                           7, 0, true, b0, {0x01});
    auto f1 = makeWaiFrame(WaiType::kUnicast, WaiSubtype::kAuthActivation,
                           7, 1, false, b1, {0x02});

    CHECK_STATUS(reasm.ingest(f0.data(), f0.size(), msg), Status::kOk);
    CHECK_STATUS(reasm.ingest(f1.data(), f1.size(), msg),
                 Status::kBindingMismatch);
}

WAPI_TEST(wai_enforces_state_machine) {
    WaiReassembler reasm;
    const auto binding = makeBinding(0x40);
    WaiMessage msg;

    // Unicast key negotiation before any authentication is illegal.
    auto illegal = makeWaiFrame(WaiType::kUnicast,
                                WaiSubtype::kUnicastKeyNegotiation,
                                1, 0, false, binding, {0x09});
    CHECK_STATUS(reasm.ingest(illegal.data(), illegal.size(), msg),
                 Status::kIllegalStateTransition);

    // Correct ordering.
    auto activation = makeWaiFrame(WaiType::kUnicast,
                                   WaiSubtype::kAuthActivation,
                                   2, 0, false, binding, {0x01});
    auto response = makeWaiFrame(WaiType::kUnicast,
                                 WaiSubtype::kAccessAuthResponse,
                                 3, 0, false, binding, {0x02});
    auto unicast = makeWaiFrame(WaiType::kUnicast,
                                WaiSubtype::kUnicastKeyNegotiation,
                                4, 0, false, binding, {0x03});
    auto multicast = makeWaiFrame(WaiType::kMulticast,
                                  WaiSubtype::kMulticastKeyAnnouncement,
                                  5, 0, false, binding, {0x04});

    CHECK_STATUS(reasm.ingest(activation.data(), activation.size(), msg), Status::kOk);
    CHECK_STATUS(reasm.ingest(response.data(), response.size(), msg), Status::kOk);
    CHECK_STATUS(reasm.ingest(unicast.data(), unicast.size(), msg), Status::kOk);
    CHECK_STATUS(reasm.ingest(multicast.data(), multicast.size(), msg), Status::kOk);

    // Multicast announcement carried in a unicast type is a type/subtype violation.
    auto wrongType = makeWaiFrame(WaiType::kUnicast,
                                  WaiSubtype::kMulticastKeyAnnouncement,
                                  6, 0, false, binding, {0x05});
    CHECK_STATUS(reasm.ingest(wrongType.data(), wrongType.size(), msg),
                 Status::kUnknownType);
}

WAPI_TEST(wai_rejects_bad_version_and_reserved) {
    WaiReassembler reasm;
    const auto binding = makeBinding(0x50);
    WaiMessage msg;

    auto frame = makeWaiFrame(WaiType::kUnicast, WaiSubtype::kAuthActivation,
                              1, 0, false, binding, {0x01});
    frame[0] = 0x00;
    frame[1] = 0x02;  // version = 2
    CHECK_STATUS(reasm.ingest(frame.data(), frame.size(), msg),
                 Status::kBadVersion);

    auto frame2 = makeWaiFrame(WaiType::kUnicast, WaiSubtype::kAuthActivation,
                               2, 0, false, binding, {0x01});
    frame2[4] = 0x08;  // reserved byte non-zero
    CHECK_STATUS(reasm.ingest(frame2.data(), frame2.size(), msg),
                 Status::kBadReserved);
}

WAPI_TEST(wai_rejects_replayed_packet_sequence) {
    WaiReassembler reasm;
    const auto binding = makeBinding(0x60);
    WaiMessage msg;

    auto first = makeWaiFrame(WaiType::kUnicast, WaiSubtype::kAuthActivation,
                              50, 0, false, binding, {0x01});
    CHECK_STATUS(reasm.ingest(first.data(), first.size(), msg), Status::kOk);

    auto replay = makeWaiFrame(WaiType::kUnicast, WaiSubtype::kAccessAuthRequest,
                               50, 0, false, binding, {0x02});
    CHECK_STATUS(reasm.ingest(replay.data(), replay.size(), msg),
                 Status::kReplay);
}
