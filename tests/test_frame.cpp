#include "test_helpers.hpp"

#include <cstring>

using namespace lorawan11;
using namespace ltest;

TEST_CASE("parse full uplink FHDR with FOpts and FPort") {
    const std::vector<uint8_t> fopts = fromHex("020304");  // 3 MAC cmd bytes
    const std::vector<uint8_t> tail = fromHex("01aabb");     // FPort=1 + payload
    std::vector<uint8_t> frame = buildDataMessage(
        MType::UnconfirmedDataUp, 0x01020304u,
        makeFCtrl(/*downlink=*/false, /*ack=*/false, /*adrAckReq=*/false,
                  /*adr=*/false, static_cast<uint8_t>(fopts.size())),
        0x1234, fopts, tail);
    const Mic4 fakeMic = micFromHex("deadbeef");
    frame = withMic(frame, fakeMic);

    CHECK_EQ(frame.size(), 18u);  // 1 MHDR + 7 FHDR + 3 FOpts + 3 tail + 4 MIC

    const FrameParseResult result = parseDataFrame(frame.data(), frame.size());
    CHECK(result.ok());
    if (!result.ok()) return;

    const ParsedFrame& f = result.frame;
    CHECK_EQ(f.mhdr.raw, 0x40u);
    CHECK_EQ(f.mhdr.mtype, MType::UnconfirmedDataUp);
    CHECK_EQ(f.mhdr.major, 0u);
    CHECK_EQ(f.fhdr.devAddr, 0x01020304u);
    CHECK_EQ(f.fhdr.fctrl.foptsLen, 3u);
    CHECK_EQ(f.fhdr.fctrl.fDir, false);
    CHECK_EQ(f.fhdr.fcnt16, 0x1234u);
    CHECK_EQ(f.fhdr.length, 10u);
    CHECK_EQ(f.fhdr.fopts.size(), 3u);
    CHECK_HEX_EQ(std::vector<uint8_t>(f.fhdr.fopts.data(),
                                      f.fhdr.fopts.data() + f.fhdr.fopts.size()),
                 "020304");
    CHECK_EQ(f.hasFPort, true);
    CHECK_EQ(f.fPort, 1u);
    CHECK_EQ(f.frmPayload.size(), 2u);
    CHECK_HEX_EQ(std::vector<uint8_t>(f.frmPayload.data(),
                                      f.frmPayload.data() + f.frmPayload.size()),
                 "aabb");
    CHECK_EQ(f.mic.size(), 4u);
    CHECK_HEX_EQ(std::vector<uint8_t>(f.mic.data(), f.mic.data() + 4),
                 "deadbeef");
    CHECK_EQ(f.message.size(), 14u);  // everything before MIC
    CHECK_EQ(f.micOffset, 14u);
    // message starts with MHDR and ends with FRMPayload.
    CHECK_EQ(f.message[0], 0x40u);
    CHECK_EQ(f.message[f.message.size() - 1], 0xbbu);
}

TEST_CASE("parse minimal data frame without FOpts or FPort") {
    std::vector<uint8_t> frame = buildDataMessage(
        MType::ConfirmedDataUp, 0x0a0b0c0d,
        makeFCtrl(false, true, false, true, 0), 0x0000, {}, {});
    frame = withMic(frame, micFromHex("00112233"));

    CHECK_EQ(frame.size(), 12u);
    const FrameParseResult result = parseDataFrame(frame);
    CHECK(result.ok());
    if (!result.ok()) return;
    const ParsedFrame& f = result.frame;
    CHECK_EQ(f.mhdr.mtype, MType::ConfirmedDataUp);
    CHECK_EQ(f.fhdr.devAddr, 0x0a0b0c0du);
    CHECK_EQ(f.fhdr.fctrl.ack, true);
    CHECK_EQ(f.fhdr.fctrl.adr, true);
    CHECK_EQ(f.fhdr.fctrl.foptsLen, 0u);
    CHECK_EQ(f.fhdr.fopts.size(), 0u);
    CHECK_EQ(f.hasFPort, false);
    CHECK_EQ(f.frmPayload.size(), 0u);
    CHECK_EQ(f.message.size(), 8u);  // MHDR + 7 FHDR
}

TEST_CASE("parser rejects truncated and inconsistent frames") {
    // Too short even for the minimum data frame.
    const std::vector<uint8_t> shortFrame = fromHex("40040302010005");
    CHECK_EQ(parseDataFrame(shortFrame).status, Status::FrameTooShort);
    CHECK_EQ(parseDataFrame(nullptr, 0).status, Status::FrameTooShort);

    // Major != 0 (future LoRaWAN major) rejected.
    std::vector<uint8_t> badMajor = buildDataMessage(
        MType::UnconfirmedDataUp, 1, 0x00, 0, {}, {});
    badMajor[0] = 0x03;  // MType bits 000 + Major=3
    badMajor = withMic(badMajor, micFromHex("00000000"));
    CHECK_EQ(parseDataFrame(badMajor).status, Status::BadMhdr);

    // JoinRequest MHDR must not be parsed as a data frame.
    std::vector<uint8_t> joinLike = fromHex(
        "00112233445566778899aabbccddeeff0001") ;
    joinLike = withMic(joinLike, micFromHex("12345678"));
    CHECK_EQ(parseDataFrame(joinLike).status, Status::BadMhdr);

    // FCtrl direction contradicts MType direction class.
    std::vector<uint8_t> dirMismatch = buildDataMessage(
        MType::UnconfirmedDataUp, 1, makeFCtrl(true, false, false, false, 0),
        0, {}, {});
    dirMismatch = withMic(dirMismatch, micFromHex("00000000"));
    CHECK_EQ(parseDataFrame(dirMismatch).status, Status::BadMhdr);

    // FOptsLen=15 but the buffer cannot carry 15 FOpts plus MIC.
    std::vector<uint8_t> foptsOverrun = buildDataMessage(
        MType::UnconfirmedDataUp, 1, 0x0F, 0, {}, {});
    foptsOverrun = withMic(foptsOverrun, micFromHex("00000000"));
    CHECK_EQ(parseDataFrame(foptsOverrun).status, Status::TruncatedFhdr);

    // Downlink data frame with consistent direction parses.
    std::vector<uint8_t> down = buildDataMessage(
        MType::UnconfirmedDataDown, 0xdeadbeef,
        makeFCtrl(true, true, false, true, 0), 7, {}, fromHex("02"));
    down = withMic(down, micFromHex("ffffffff"));
    const FrameParseResult downResult = parseDataFrame(down);
    CHECK(downResult.ok());
    if (downResult.ok()) {
        CHECK_EQ(downResult.frame.fhdr.fctrl.fDir, true);
        CHECK_EQ(downResult.frame.fPort, 2u);
    }
}

TEST_CASE("join frame view splits MHDR message and MIC") {
    // LoRaWAN 1.1 JoinRequest: MHDR + JoinEUI(8) + DevEUI(8) + DevNonce(2)
    // + MIC(4) = 23 octets.
    std::vector<uint8_t> joinReq = fromHex(
        "00"
        "1122334455667788"
        "aabbccddeeff0011"
        "0100");
    joinReq = withMic(joinReq, micFromHex("a1b2c3d4"));
    CHECK_EQ(joinReq.size(), 23u);

    JoinFrameView view;
    CHECK_EQ(parseJoinFrameView(joinReq, MType::JoinRequest, view),
             Status::Ok);
    CHECK_EQ(view.mhdr.mtype, MType::JoinRequest);
    CHECK_EQ(view.message.size(), 19u);
    CHECK_EQ(view.mic.size(), 4u);
    CHECK_HEX_EQ(std::vector<uint8_t>(view.mic.data(), view.mic.data() + 4),
                 "a1b2c3d4");

    JoinFrameView wrong;
    CHECK_EQ(parseJoinFrameView(joinReq, MType::JoinAccept, wrong),
             Status::BadMhdr);

    const std::vector<uint8_t> tooShort = fromHex("000102");
    JoinFrameView shortView;
    CHECK_EQ(parseJoinFrameView(tooShort, MType::JoinRequest, shortView),
             Status::FrameTooShort);
}

TEST_CASE("MType classification helpers") {
    CHECK(isDataMType(MType::UnconfirmedDataUp));
    CHECK(isDataMType(MType::ConfirmedDataDown));
    CHECK(!isDataMType(MType::JoinRequest));
    CHECK(isUplinkMType(MType::JoinRequest));
    CHECK(isUplinkMType(MType::RejoinRequest));
    CHECK(!isUplinkMType(MType::UnconfirmedDataDown));
    CHECK(isDownlinkDataMType(MType::ConfirmedDataDown));
    CHECK(std::string(mtypeToString(MType::JoinAccept)) == "JoinAccept");
}
