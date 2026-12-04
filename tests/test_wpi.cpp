#include "test_framework.hpp"
#include "wapi/wpi.hpp"

using namespace wapi;

namespace {

WpiKey makeKey() {
    WpiKey k;
    for (std::size_t i = 0; i < 16; ++i) {
        k.dataKey[i] = uint8_t(0x20 + i);
        k.micKey[i] = uint8_t(0x60 + i);
    }
    return k;
}

}  // namespace

WAPI_TEST(wpi_unicast_protect_unprotect_roundtrip) {
    WpiEngine engine;
    CHECK_STATUS(engine.installKey(7, makeKey()), Status::kOk);

    const Bytes header = {0xAA, 0xBB, 0xCC, 0xDD};
    const Bytes payload = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17};

    Bytes frame1, frame2;
    CHECK_STATUS(engine.protect(7, false, WpiDirection::kEven, header, payload, frame1),
                 Status::kOk);
    CHECK_STATUS(engine.protect(7, false, WpiDirection::kEven, header, payload, frame2),
                 Status::kOk);

    WpiHeader h1;
    CHECK_STATUS(parseWpiHeader(frame1.data(), frame1.size(), h1), Status::kOk);
    CHECK_EQ(h1.keyIndex, 7);
    CHECK(h1.multicast == false);
    CHECK(h1.reserved == 0);
    CHECK(h1.packetNumber == U128(0, 0));       // first even PN

    WpiHeader h2;
    CHECK_STATUS(parseWpiHeader(frame2.data(), frame2.size(), h2), Status::kOk);
    CHECK(h2.packetNumber == U128(0, 2));       // step of 2

    Bytes gotHeader, gotPayload;
    CHECK_STATUS(engine.unprotect(frame1, WpiDirection::kEven, gotHeader, gotPayload),
                 Status::kOk);
    CHECK(gotHeader == header);
    CHECK(gotPayload == payload);

    CHECK_STATUS(engine.unprotect(frame2, WpiDirection::kEven, gotHeader, gotPayload),
                 Status::kOk);
    CHECK(gotPayload == payload);
}

WAPI_TEST(wpi_unicast_parity_partition_enforced) {
    WpiEngine engine;
    CHECK_STATUS(engine.installKey(3, makeKey()), Status::kOk);

    Bytes frameEven, frameOdd;
    const Bytes hdr = {0x01};
    const Bytes data = {0x10, 0x20};
    CHECK_STATUS(engine.protect(3, false, WpiDirection::kEven, hdr, data, frameEven),
                 Status::kOk);

    WpiEngine receiver;
    CHECK_STATUS(receiver.installKey(3, makeKey()), Status::kOk);
    Bytes rh, rp;
    // Even-PN frame presented to odd direction must be rejected.
    CHECK_STATUS(receiver.unprotect(frameEven, WpiDirection::kOdd, rh, rp),
                 Status::kParityViolation);
    // Correct direction succeeds.
    CHECK_STATUS(receiver.unprotect(frameEven, WpiDirection::kEven, rh, rp),
                 Status::kOk);

    // A second even frame has PN=2; feeding it again is a replay.
    CHECK_STATUS(engine.protect(3, false, WpiDirection::kEven, hdr, data, frameOdd),
                 Status::kOk);
    CHECK_STATUS(receiver.unprotect(frameEven, WpiDirection::kEven, rh, rp),
                 Status::kReplay);
}

WAPI_TEST(wpi_multicast_uses_step_one) {
    WpiEngine engine;
    CHECK_STATUS(engine.installKey(11, makeKey()), Status::kOk);

    const Bytes hdr = {0x77};
    const Bytes data = {0xAB, 0xCD};
    Bytes f1, f2, f3;
    CHECK_STATUS(engine.protect(11, true, WpiDirection::kEven, hdr, data, f1), Status::kOk);
    CHECK_STATUS(engine.protect(11, true, WpiDirection::kEven, hdr, data, f2), Status::kOk);
    CHECK_STATUS(engine.protect(11, true, WpiDirection::kEven, hdr, data, f3), Status::kOk);

    WpiHeader a, b, c;
    parseWpiHeader(f1.data(), f1.size(), a);
    parseWpiHeader(f2.data(), f2.size(), b);
    parseWpiHeader(f3.data(), f3.size(), c);
    CHECK(a.packetNumber == U128(0, 1));
    CHECK(b.packetNumber == U128(0, 2));
    CHECK(c.packetNumber == U128(0, 3));
    CHECK(a.multicast == true);
}

WAPI_TEST(wpi_rejects_reserved_nonzero) {
    WpiEngine engine;
    CHECK_STATUS(engine.installKey(4, makeKey()), Status::kOk);
    Bytes frame;
    CHECK_STATUS(engine.protect(4, false, WpiDirection::kEven, {0x02}, {0x03}, frame),
                 Status::kOk);
    frame[1] = 0x0F;  // corrupt reserved byte

    WpiHeader hdr;
    CHECK_STATUS(parseWpiHeader(frame.data(), frame.size(), hdr),
                 Status::kBadReserved);
}

WAPI_TEST(wpi_rejects_unknown_key_and_key_switch_replay) {
    WpiEngine engine;
    CHECK_STATUS(engine.installKey(5, makeKey()), Status::kOk);
    Bytes frame;
    CHECK_STATUS(engine.protect(5, false, WpiDirection::kOdd, {0x09}, {0x08}, frame),
                 Status::kOk);

    WpiEngine receiver;
    Bytes h, p;
    // Key not installed on receiver.
    CHECK_STATUS(receiver.unprotect(frame, WpiDirection::kOdd, h, p),
                 Status::kUnknownKey);

    CHECK_STATUS(receiver.installKey(5, makeKey()), Status::kOk);
    CHECK_STATUS(receiver.unprotect(frame, WpiDirection::kOdd, h, p), Status::kOk);

    // Replay after a key switch: install a *different* key under a new index, then
    // resend the old frame. Old replay state still remembers the consumed PN.
    WpiKey other = makeKey();
    other.dataKey[0] ^= 0x01;
    CHECK_STATUS(receiver.installKey(6, other), Status::kOk);
    CHECK_STATUS(receiver.unprotect(frame, WpiDirection::kOdd, h, p),
                 Status::kReplay);
}

WAPI_TEST(wpi_bad_mic_on_tampered_frame) {
    WpiEngine engine;
    CHECK_STATUS(engine.installKey(8, makeKey()), Status::kOk);
    Bytes frame;
    CHECK_STATUS(engine.protect(8, true, WpiDirection::kEven, {0x05}, {0x06, 0x07}, frame),
                 Status::kOk);

    // Flip a ciphertext byte (after the 18-byte header + 1 length prefix + 1 outer byte).
    const std::size_t ctIndex = 18 + 1 + 1;
    frame[ctIndex] ^= 0x55;

    Bytes h, p;
    CHECK_STATUS(engine.unprotect(frame, WpiDirection::kEven, h, p),
                 Status::kBadMic);
}

WAPI_TEST(wpi_rejects_pn_rollback) {
    WpiEngine rx;
    CHECK_STATUS(rx.installKey(9, makeKey()), Status::kOk);
    WpiEngine tx;
    CHECK_STATUS(tx.installKey(9, makeKey()), Status::kOk);

    const Bytes h = {0x03}, d = {0x04};
    Bytes f1, f2;
    CHECK_STATUS(tx.protect(9, true, WpiDirection::kEven, h, d, f1), Status::kOk);
    CHECK_STATUS(tx.protect(9, true, WpiDirection::kEven, h, d, f2), Status::kOk);

    Bytes rh, rp;
    CHECK_STATUS(rx.unprotect(f2, WpiDirection::kEven, rh, rp), Status::kOk);
    // Older PN arriving after a newer one must be treated as rollback.
    CHECK_STATUS(rx.unprotect(f1, WpiDirection::kEven, rh, rp),
                 Status::kPnRollback);
}
