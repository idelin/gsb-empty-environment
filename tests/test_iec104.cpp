#include "iec104/iec104.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

using iec104::Asdu;
using iec104::AuditResult;
using iec104::Direction;
using iec104::Error;
using iec104::ErrorCode;
using iec104::Frame;
using iec104::SessionArbiter;
using iec104::UFunction;
using Bytes = std::vector<std::uint8_t>;

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& message) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

void appendLe16(Bytes& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

void appendLe24(Bytes& bytes, std::uint32_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
}

Bytes makeU(std::uint8_t functionBit) {
    return Bytes{0x68, 0x04, static_cast<std::uint8_t>(0x03U | functionBit),
                 0x00, 0x00, 0x00};
}

Bytes makeS(std::uint16_t receiveSequence) {
    Bytes frame{0x68, 0x04, 0x01, 0x00};
    appendLe16(frame,
               static_cast<std::uint16_t>(receiveSequence << 1U));
    return frame;
}

Bytes makeI(std::uint16_t sendSequence, std::uint16_t receiveSequence,
            const Bytes& asdu) {
    Bytes frame;
    frame.push_back(0x68);
    frame.push_back(
        static_cast<std::uint8_t>((asdu.size() + 4U) & 0xFFU));
    appendLe16(frame,
               static_cast<std::uint16_t>(sendSequence << 1U));
    appendLe16(frame,
               static_cast<std::uint16_t>(receiveSequence << 1U));
    frame.insert(frame.end(), asdu.begin(), asdu.end());
    return frame;
}

Bytes makeAsdu(std::uint8_t type, bool sequential, std::uint8_t count,
               std::uint8_t cause, std::uint16_t commonAddress,
               const Bytes& body, bool negative = false,
               std::uint8_t originator = 0) {
    Bytes asdu;
    asdu.push_back(type);
    asdu.push_back(static_cast<std::uint8_t>(
        (sequential ? 0x80U : 0x00U) | count));
    const std::uint16_t cot = static_cast<std::uint16_t>(
        cause | (negative ? 0x40U : 0x00U) |
        (static_cast<std::uint16_t>(originator) << 8U));
    appendLe16(asdu, cot);
    appendLe16(asdu, commonAddress);
    asdu.insert(asdu.end(), body.begin(), body.end());
    return asdu;
}

void appendObject(Bytes& body, std::uint32_t ioa, const Bytes& payload) {
    appendLe24(body, ioa);
    body.insert(body.end(), payload.begin(), payload.end());
}

Bytes monitorBody(std::uint32_t ioa = 100, std::uint8_t siq = 1) {
    Bytes body;
    appendObject(body, ioa, Bytes{siq});
    return body;
}

Bytes makeMonitorI(std::uint16_t ns, std::uint16_t nr,
                   std::uint16_t commonAddress = 1) {
    return makeI(ns, nr,
                 makeAsdu(iec104::type_id::M_SP_NA_1, false, 1, 3,
                          commonAddress, monitorBody()));
}

Bytes makeCp56(std::uint16_t milliseconds = 12345, std::uint8_t minute = 30,
               std::uint8_t hour = 12, std::uint8_t day = 5,
               std::uint8_t month = 6, std::uint8_t year = 25);

Bytes makeSboAsdu(std::uint8_t type, std::uint8_t commandByte,
                  std::uint8_t cause, std::uint16_t commonAddress,
                  std::uint32_t ioa, bool negative = false) {
    Bytes body;
    Bytes payload{commandByte};
    if (type == iec104::type_id::C_SC_TA_1 ||
        type == iec104::type_id::C_DC_TA_1) {
        const auto time = makeCp56();
        payload.insert(payload.end(), time.begin(), time.end());
    }
    appendObject(body, ioa, payload);
    return makeAsdu(type, false, 1, cause, commonAddress, body, negative);
}

Bytes makeCp56(std::uint16_t milliseconds, std::uint8_t minute,
               std::uint8_t hour, std::uint8_t day, std::uint8_t month,
               std::uint8_t year) {
    Bytes time;
    appendLe16(time, milliseconds);
    time.push_back(minute);
    time.push_back(hour);
    time.push_back(day);
    time.push_back(month);
    time.push_back(year);
    return time;
}

Bytes makeTimedMeasuredAsdu(const Bytes& cp56) {
    Bytes payload{0x00, 0x00, 0x00, 0x00, 0x00};
    payload.insert(payload.end(), cp56.begin(), cp56.end());
    Bytes body;
    appendObject(body, 200, payload);
    return makeAsdu(iec104::type_id::M_ME_TF_1, false, 1, 3, 1, body);
}

void startSession(SessionArbiter& session,
                  SessionArbiter::TimePoint now) {
    AuditResult result =
        session.process(iec104::decode(makeU(0x04)).value(),
                        Direction::MasterToStation, now);
    check(result.accepted, "STARTDT_ACT is accepted");
    result = session.process(iec104::decode(makeU(0x08)).value(),
                             Direction::StationToMaster,
                             now + std::chrono::milliseconds(1));
    check(result.accepted, "STARTDT_CON is accepted");
    check(session.trafficStarted(), "session is started after STARTDT_CON");
}

void expectDecodeError(const Bytes& bytes, ErrorCode code,
                       const std::string& name) {
    Error error;
    const auto frame = iec104::decode(
        std::string_view(reinterpret_cast<const char*>(bytes.data()),
                         bytes.size()),
        &error);
    check(!frame.has_value(), name + " is rejected");
    check(error.code == code, name + " reports the expected error");
}

void expectDecodeOk(const Bytes& bytes, const std::string& name) {
    Error error;
    const auto frame = iec104::decode(
        std::string_view(reinterpret_cast<const char*>(bytes.data()),
                         bytes.size()),
        &error);
    check(frame.has_value(), name + " is accepted");
    check(!error, name + " has no decode error");
}

void testFrameFormatsAndAsduFields() {
    const auto startAct = iec104::decode(makeU(0x04));
    check(startAct.has_value(), "valid STARTDT_ACT decodes");
    check(startAct->kind == iec104::FrameKind::UFrame, "U-frame kind");
    check(startAct->uFunction == UFunction::StartDtAct,
          "STARTDT_ACT function");

    const auto sFrame = iec104::decode(makeS(7));
    check(sFrame.has_value(), "valid S-frame decodes");
    check(sFrame->kind == iec104::FrameKind::SFrame, "S-frame kind");
    check(sFrame->receiveSequence == 7, "S-frame N(R)");

    const Bytes asdu = makeAsdu(
        iec104::type_id::M_ME_NC_1, false, 1, 3, 0x1234,
        [] {
            Bytes body;
            appendObject(body, 0x010203,
                         Bytes{0x00, 0x00, 0x80, 0x3F, 0x00});
            return body;
        }());
    const auto iFrame = iec104::decode(makeI(9, 4, asdu));
    check(iFrame.has_value(), "valid I-frame decodes");
    check(iFrame->kind == iec104::FrameKind::IFrame, "I-frame kind");
    check(iFrame->sendSequence == 9, "I-frame N(S)");
    check(iFrame->receiveSequence == 4, "I-frame N(R)");
    check(iFrame->asdu.has_value(), "I-frame carries ASDU");
    check(iFrame->asdu->type == iec104::type_id::M_ME_NC_1, "Type ID");
    check(iFrame->asdu->objectCount == 1, "VSQ object count");
    check(iFrame->asdu->cot.cause == 3, "COT cause");
    check(iFrame->asdu->cot.originatorAddress == 0, "COT originator");
    check(iFrame->asdu->commonAddress == 0x1234, "COA");
    check(iFrame->asdu->objects[0].ioa == 0x010203, "IOA");
    check(iFrame->asdu->objects[0].payload.size() == 5,
          "M_ME_NC_1 payload size");

    Bytes sequentialBody;
    appendLe24(sequentialBody, 300);
    sequentialBody.push_back(1);
    sequentialBody.push_back(0);
    sequentialBody.push_back(1);
    const auto sequential = iec104::decode(makeI(
        0, 0, makeAsdu(iec104::type_id::M_SP_NA_1, true, 3, 3, 1,
                       sequentialBody)));
    check(sequential.has_value(), "SQ sequential ASDU decodes");
    check(sequential->asdu->objects[0].ioa == 300, "sequential first IOA");
    check(sequential->asdu->objects[1].ioa == 301, "sequential second IOA");
    check(sequential->asdu->objects[2].ioa == 302, "sequential third IOA");
}

void testApciValidation() {
    expectDecodeError(Bytes{0x69, 0x04, 0x03, 0x00, 0x00, 0x00},
                      ErrorCode::InvalidStartByte, "wrong start byte");
    expectDecodeError(Bytes{0x68, 0x03, 0x03, 0x00, 0x00},
                      ErrorCode::InvalidApduLength, "length below 4");
    expectDecodeError(Bytes{0x68, 0xFE, 0x03, 0x00, 0x00, 0x00},
                      ErrorCode::InvalidApduLength, "length above 253");

    Bytes mismatch = makeU(0x08);
    mismatch.push_back(0x00);
    expectDecodeError(mismatch, ErrorCode::ApduLengthMismatch,
                      "buffer larger than declared APDU length");

    Bytes malformedS = makeS(1);
    malformedS[2] = 0x05;
    expectDecodeError(malformedS, ErrorCode::InvalidSFrameControl,
                      "S-frame non-fixed first control octet");

    Bytes sWithAsdu = makeU(0x08);
    sWithAsdu[2] = 0x01;
    sWithAsdu[1] = 0x06;
    sWithAsdu.push_back(0x00);
    sWithAsdu.push_back(0x00);
    expectDecodeError(sWithAsdu, ErrorCode::AsduOnSFrame,
                      "S-frame with ASDU");

    Bytes multiU = makeU(0x04);
    multiU[2] = 0x17;
    expectDecodeError(multiU, ErrorCode::InvalidUFrameControl,
                      "U-frame with multiple control bits");

    Bytes badUHigh = makeU(0x04);
    badUHigh[3] = 0x01;
    expectDecodeError(badUHigh, ErrorCode::InvalidUFrameControl,
                      "U-frame nonzero reserved control octet");

    Bytes uWithAsdu = makeU(0x08);
    uWithAsdu[1] = 0x06;
    uWithAsdu.push_back(0x00);
    uWithAsdu.push_back(0x00);
    expectDecodeError(uWithAsdu, ErrorCode::AsduOnUFrame,
                      "U-frame with extra ASDU bytes");

    Bytes oddNr = makeMonitorI(0, 0);
    oddNr[4] = static_cast<std::uint8_t>(oddNr[4] | 0x01U);
    expectDecodeError(oddNr, ErrorCode::InvalidIFrameControl,
                      "I-frame odd reserved N(R) bit");

    Bytes shortI{0x68, 0x04, 0x00, 0x00, 0x00, 0x00};
    expectDecodeError(shortI, ErrorCode::MissingAsdu,
                      "I-frame without ASDU");
}

void testVsqAndObjectBounds() {
    Bytes zeroCount;
    appendLe24(zeroCount, 100);
    zeroCount.push_back(1);
    expectDecodeError(
        makeI(0, 0, makeAsdu(iec104::type_id::M_SP_NA_1, false, 0, 3, 1,
                             zeroCount)),
        ErrorCode::InvalidVsq, "VSQ object count zero");

    Bytes oneObject;
    appendObject(oneObject, 100, Bytes{1});
    expectDecodeError(
        makeI(0, 0, makeAsdu(iec104::type_id::M_SP_NA_1, false, 2, 3, 1,
                             oneObject)),
        ErrorCode::TruncatedInformationObject,
        "discrete VSQ 2 with one object");

    Bytes badSequential;
    appendLe24(badSequential, 100);
    badSequential.push_back(1);
    expectDecodeError(
        makeI(0, 0, makeAsdu(iec104::type_id::M_SP_NA_1, true, 2, 3, 1,
                             badSequential)),
        ErrorCode::TruncatedInformationObject,
        "sequential VSQ 2 with one payload");

    Bytes overflow;
    appendLe24(overflow, 0xFFFFFEU);
    overflow.push_back(1);
    overflow.push_back(1);
    overflow.push_back(1);
    expectDecodeError(
        makeI(0, 0, makeAsdu(iec104::type_id::M_SP_NA_1, true, 3, 3, 1,
                             overflow)),
        ErrorCode::InformationObjectAddressOverflow,
        "sequential IOA wrapping past 24 bits");

    Bytes reserved;
    appendObject(reserved, 100, Bytes{0x00});
    expectDecodeError(
        makeI(0, 0, makeAsdu(41, false, 1, 3, 1, reserved)),
        ErrorCode::UnsupportedTypeId, "reserved Type ID 41");

    Bytes truncatedMeasured;
    appendObject(truncatedMeasured, 100, Bytes{0, 0, 0, 0});
    expectDecodeError(
        makeI(0, 0, makeAsdu(iec104::type_id::M_ME_NC_1, false, 1, 3, 1,
                             truncatedMeasured)),
        ErrorCode::TruncatedInformationObject,
        "M_ME_NC_1 missing QDS byte");

    Bytes trailingAsdu = makeAsdu(iec104::type_id::M_SP_NA_1, false, 1, 3,
                                  1, monitorBody());
    trailingAsdu.push_back(0xAA);
    expectDecodeError(makeI(0, 0, trailingAsdu),
                      ErrorCode::TrailingAsduData,
                      "tailing octet after information object");
}

void testCp56Time2a() {
    expectDecodeOk(makeI(0, 0, makeTimedMeasuredAsdu(makeCp56())),
                   "valid CP56Time2a");

    Bytes badMinute = makeCp56();
    badMinute[2] = 60;
    expectDecodeError(makeI(0, 0, makeTimedMeasuredAsdu(badMinute)),
                      ErrorCode::InvalidCp56Time2a,
                      "CP56Time2a minute 60");

    Bytes badMilliseconds = makeCp56();
    badMilliseconds[0] = 0x60;
    badMilliseconds[1] = 0xEA;
    expectDecodeError(makeI(0, 0, makeTimedMeasuredAsdu(badMilliseconds)),
                      ErrorCode::InvalidCp56Time2a,
                      "CP56Time2a milliseconds 60000");

    Bytes invalidFlag = makeCp56();
    invalidFlag[2] = static_cast<std::uint8_t>(30 | 0x80U);
    expectDecodeError(makeI(0, 0, makeTimedMeasuredAsdu(invalidFlag)),
                      ErrorCode::InvalidCp56Time2a,
                      "CP56Time2a invalid minute flag");

    Bytes badHour = makeCp56();
    badHour[3] = 24;
    expectDecodeError(makeI(0, 0, makeTimedMeasuredAsdu(badHour)),
                      ErrorCode::InvalidCp56Time2a,
                      "CP56Time2a hour 24");

    Bytes badDay = makeCp56();
    badDay[4] = 0;
    expectDecodeError(makeI(0, 0, makeTimedMeasuredAsdu(badDay)),
                      ErrorCode::InvalidCp56Time2a,
                      "CP56Time2a day zero");

    Bytes badMonth = makeCp56();
    badMonth[5] = 13;
    expectDecodeError(makeI(0, 0, makeTimedMeasuredAsdu(badMonth)),
                      ErrorCode::InvalidCp56Time2a,
                      "CP56Time2a month 13");

    Bytes firstInvalidBody;
    Bytes invalidFirst = makeCp56();
    invalidFirst[2] = 60;
    Bytes validSecond = makeCp56();
    Bytes invalidPayload{0x00, 0x00, 0x00, 0x00, 0x00};
    invalidPayload.insert(invalidPayload.end(), invalidFirst.begin(),
                          invalidFirst.end());
    Bytes validPayload{0x00, 0x00, 0x00, 0x00, 0x00};
    validPayload.insert(validPayload.end(), validSecond.begin(),
                        validSecond.end());
    appendObject(firstInvalidBody, 300, invalidPayload);
    appendObject(firstInvalidBody, 301, validPayload);
    expectDecodeError(
        makeI(0, 0,
              makeAsdu(iec104::type_id::M_ME_TF_1, false, 2, 3, 1,
                       firstInvalidBody)),
        ErrorCode::InvalidCp56Time2a,
        "invalid CP56Time2a in first of multiple objects");
}

void testStartAndSequenceArbitration() {
    SessionArbiter session("client-1");
    SessionArbiter::TimePoint now{};

    const auto beforeStart =
        session.inspect(makeMonitorI(0, 0), Direction::MasterToStation, now);
    check(beforeStart.code == ErrorCode::SessionNotStarted,
          "I-frame before STARTDT_CON is rejected");

    startSession(session, now);

    const auto ackBeforeSend = session.inspect(
        makeS(1), Direction::StationToMaster,
        now + std::chrono::milliseconds(4));
    check(ackBeforeSend.code == ErrorCode::InvalidAcknowledgement,
          "S-frame cannot acknowledge unsent frames");

    const auto first = session.inspect(
        makeMonitorI(0, 0), Direction::MasterToStation,
        now + std::chrono::milliseconds(5));
    check(first.accepted, "first in-order I-frame is accepted");

    const auto replay = session.inspect(
        makeMonitorI(0, 0), Direction::MasterToStation,
        now + std::chrono::milliseconds(6));
    check(replay.code == ErrorCode::SequenceReplay,
          "N(S) replay is rejected");

    const auto acks = session.inspect(
        makeS(1), Direction::StationToMaster,
        now + std::chrono::milliseconds(7));
    check(acks.accepted, "S-frame with valid cumulative N(R) is accepted");

    const auto ahead = session.inspect(
        makeS(4), Direction::StationToMaster,
        now + std::chrono::milliseconds(8));
    check(ahead.code == ErrorCode::InvalidAcknowledgement,
          "forged future N(R) is rejected");

    const auto next = session.inspect(
        makeMonitorI(1, 0), Direction::MasterToStation,
        now + std::chrono::milliseconds(9));
    check(next.accepted, "next N(S) after acknowledged frame is accepted");

    const auto forgedNr = session.inspect(
        makeMonitorI(2, 2), Direction::MasterToStation,
        now + std::chrono::milliseconds(10));
    check(forgedNr.code == ErrorCode::InvalidAcknowledgement,
          "I-frame N(R) ahead of station N(S) is rejected");
}

void testSequenceJumpAndWindows() {
    SessionArbiter::TimePoint now{};

    {
        SessionArbiter jump("client-jump");
        startSession(jump, now);
        const auto result = jump.inspect(
            makeMonitorI(5, 0), Direction::MasterToStation,
            now + std::chrono::milliseconds(5));
        check(result.code == ErrorCode::SequenceReplay,
              "N(S) jump is rejected");
    }

    {
        iec104::SessionConfig config;
        config.k = 2;
        config.w = 20;
        SessionArbiter window("client-k", config);
        startSession(window, now);

        check(window.inspect(makeMonitorI(0, 0),
                             Direction::MasterToStation, now)
                  .accepted,
              "k window frame 1 accepted");
        check(window.inspect(makeMonitorI(1, 0),
                             Direction::MasterToStation, now)
                  .accepted,
              "k window frame 2 accepted");

        const auto exceeded = window.inspect(
            makeMonitorI(2, 0), Direction::MasterToStation, now);
        check(exceeded.code == ErrorCode::SendWindowExceeded,
              "unacknowledged frame count above k is rejected");

        check(window.inspect(makeS(2), Direction::StationToMaster, now)
                  .accepted,
              "S-frame releases the k window");
        check(window.inspect(makeMonitorI(2, 0),
                             Direction::MasterToStation, now)
                  .accepted,
              "frame after window release is accepted");
    }

    {
        iec104::SessionConfig config;
        config.k = 20;
        config.w = 2;
        SessionArbiter window("client-w", config);
        startSession(window, now);
        window.inspect(makeMonitorI(0, 0), Direction::MasterToStation, now);
        window.inspect(makeMonitorI(1, 0), Direction::MasterToStation, now);
        const auto exceeded = window.inspect(
            makeMonitorI(2, 0), Direction::MasterToStation, now);
        check(exceeded.code == ErrorCode::ReceiveWindowExceeded,
              "receive window w without an acknowledgement is enforced");
    }
}

void testBidirectionalFlowAndStop() {
    SessionArbiter session("client-bidirectional");
    SessionArbiter::TimePoint now{};
    startSession(session, now);

    check(session.inspect(makeMonitorI(0, 0),
                          Direction::MasterToStation, now)
              .accepted,
          "master I-frame accepted");
    check(session.inspect(makeMonitorI(0, 1),
                          Direction::StationToMaster, now)
              .accepted,
          "station I-frame acknowledges and sends");
    check(session.inspect(makeS(1), Direction::MasterToStation, now)
              .accepted,
          "master S-frame acknowledges station I-frame");

    const auto stopped = session.inspect(
        makeU(0x10), Direction::MasterToStation, now);
    check(stopped.accepted, "STOPDT_ACT accepted");
    check(!session.trafficStarted(), "STOPDT_ACT stops traffic");

    const auto afterStop = session.inspect(
        makeMonitorI(1, 1), Direction::MasterToStation, now);
    check(afterStop.code == ErrorCode::SessionNotStarted,
          "I-frame after STOPDT is rejected");
}

void testSboHappyPathAndTimestamp() {
    SessionArbiter session("client-sbo");
    SessionArbiter::TimePoint now{};
    startSession(session, now);

    const auto select = session.inspect(
        makeI(0, 0,
              makeSboAsdu(iec104::type_id::C_SC_NA_1, 0x81, 6, 1, 400)),
        Direction::MasterToStation, now);
    check(select.accepted, "valid SBO select is accepted");

    const auto confirm = session.inspect(
        makeI(0, 1,
              makeSboAsdu(iec104::type_id::C_SC_NA_1, 0x81, 7, 1, 400)),
        Direction::StationToMaster, now + std::chrono::milliseconds(2));
    check(confirm.accepted, "ACTCON confirmation is accepted");

    const auto execute = session.inspect(
        makeI(1, 1,
              makeSboAsdu(iec104::type_id::C_SC_NA_1, 0x01, 6, 1, 400)),
        Direction::MasterToStation, now + std::chrono::milliseconds(5));
    check(execute.accepted, "confirmed SBO execute with matching QOC passes");

    const auto replayExecute = session.inspect(
        makeI(2, 1,
              makeSboAsdu(iec104::type_id::C_SC_NA_1, 0x01, 6, 1, 400)),
        Direction::MasterToStation, now + std::chrono::milliseconds(6));
    check(replayExecute.code == ErrorCode::DirectExecute,
          "replayed execute without a new select is blocked");

    {
        SessionArbiter timed("client-sbo-timed");
        SessionArbiter::TimePoint t{};
        startSession(timed, t);
        const auto timedSelect = timed.inspect(
            makeI(0, 0,
                  makeSboAsdu(iec104::type_id::C_DC_TA_1, 0x82, 6, 1,
                              401)),
            Direction::MasterToStation, t);
        check(timedSelect.accepted,
              "timestamped double-command select is accepted");
        const auto timedConfirm = timed.inspect(
            makeI(0, 1,
                  makeSboAsdu(iec104::type_id::C_DC_TA_1, 0x82, 7, 1,
                              401)),
            Direction::StationToMaster, t + std::chrono::milliseconds(2));
        check(timedConfirm.accepted,
              "timestamped double-command ACTCON is accepted");
        const auto timedExecute = timed.inspect(
            makeI(1, 1,
                  makeSboAsdu(iec104::type_id::C_DC_TA_1, 0x02, 6, 1,
                              401)),
            Direction::MasterToStation, t + std::chrono::milliseconds(4));
        check(timedExecute.accepted,
              "timestamped double-command execute passes SBO checks (code " +
                  std::to_string(
                      static_cast<unsigned>(timedExecute.code)) +
                  ")");
    }
}

void testSboDirectExecute() {
    SessionArbiter session("client-direct");
    SessionArbiter::TimePoint now{};
    startSession(session, now);

    const auto direct = session.inspect(
        makeI(0, 0,
              makeSboAsdu(iec104::type_id::C_SC_NA_1, 0x01, 6, 1, 400)),
        Direction::MasterToStation, now);
    check(direct.code == ErrorCode::DirectExecute,
          "direct SBO execute is blocked");
}

void testSboBeforeConfirmation() {
    SessionArbiter session("client-before-confirm");
    SessionArbiter::TimePoint now{};
    startSession(session, now);

    const auto select = session.inspect(
        makeI(0, 0,
              makeSboAsdu(iec104::type_id::C_DC_NA_1, 0x82, 6, 1, 500)),
        Direction::MasterToStation, now);
    check(select.accepted, "double-command select is accepted");

    const auto execute = session.inspect(
        makeI(1, 0,
              makeSboAsdu(iec104::type_id::C_DC_NA_1, 0x02, 6, 1, 500)),
        Direction::MasterToStation, now + std::chrono::milliseconds(2));
    check(execute.code == ErrorCode::ExecuteBeforeConfirm,
          "execute before ACTCON is blocked");
}

void testSboParameterMismatch() {
    SessionArbiter session("client-mismatch");
    SessionArbiter::TimePoint now{};
    startSession(session, now);

    check(session.inspect(
              makeI(0, 0,
                    makeSboAsdu(iec104::type_id::C_SC_NA_1, 0x81, 6, 1,
                                600)),
              Direction::MasterToStation, now)
              .accepted,
          "select for mismatch test is accepted");
    check(session.inspect(
              makeI(0, 1,
                    makeSboAsdu(iec104::type_id::C_SC_NA_1, 0x81, 7, 1,
                                600)),
              Direction::StationToMaster, now)
              .accepted,
          "confirmation for mismatch test is accepted");

    const auto mismatch = session.inspect(
        makeI(1, 1,
              makeSboAsdu(iec104::type_id::C_SC_NA_1, 0x03, 6, 1, 600)),
        Direction::MasterToStation, now + std::chrono::milliseconds(2));
    check(mismatch.code == ErrorCode::SelectParameterMismatch,
          "execute parameter tampering is blocked");
}

void testSboTimeout() {
    SessionArbiter session("client-timeout");
    SessionArbiter::TimePoint now{};
    startSession(session, now);

    check(session.inspect(
              makeI(0, 0,
                    makeSboAsdu(iec104::type_id::C_SC_NA_1, 0x81, 6, 1,
                                700)),
              Direction::MasterToStation, now)
              .accepted,
          "select for timeout test is accepted");
    check(session.inspect(
              makeI(0, 1,
                    makeSboAsdu(iec104::type_id::C_SC_NA_1, 0x81, 7, 1,
                                700)),
              Direction::StationToMaster,
              now + std::chrono::milliseconds(10))
              .accepted,
          "confirmation for timeout test is accepted");

    const auto timeout = session.inspect(
        makeI(1, 1,
              makeSboAsdu(iec104::type_id::C_SC_NA_1, 0x01, 6, 1, 700)),
        Direction::MasterToStation,
        now + std::chrono::milliseconds(10) + session.config().sboTimeout +
            std::chrono::milliseconds(1));
    check(timeout.code == ErrorCode::SelectTimeout,
          "execute after SBO timeout is blocked");
}

void testSboRejectsWrongDirection() {
    SessionArbiter session("client-direction");
    SessionArbiter::TimePoint now{};
    startSession(session, now);

    const auto selectFromStation = session.inspect(
        makeI(0, 0,
              makeSboAsdu(iec104::type_id::C_SC_NA_1, 0x81, 6, 1, 800)),
        Direction::StationToMaster, now);
    check(selectFromStation.code == ErrorCode::CommandDirectionForbidden,
          "station-originated SBO command is blocked");
}

}  // namespace

int main() {
    testFrameFormatsAndAsduFields();
    testApciValidation();
    testVsqAndObjectBounds();
    testCp56Time2a();
    testStartAndSequenceArbitration();
    testSequenceJumpAndWindows();
    testBidirectionalFlowAndStop();
    testSboHappyPathAndTimestamp();
    testSboDirectExecute();
    testSboBeforeConfirmation();
    testSboParameterMismatch();
    testSboTimeout();
    testSboRejectsWrongDirection();

    if (failures == 0) {
        std::cout << "All " << checks << " checks passed\n";
        return 0;
    }
    std::cerr << failures << " of " << checks << " checks failed\n";
    return 1;
}
