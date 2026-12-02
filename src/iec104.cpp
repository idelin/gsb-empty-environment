#include "iec104/iec104.hpp"

#include <array>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace iec104 {

namespace {

constexpr std::uint8_t kUStartDtAct = 0x04;
constexpr std::uint8_t kUStartDtCon = 0x08;
constexpr std::uint8_t kUStopDtAct = 0x10;
constexpr std::uint8_t kUStopDtCon = 0x20;
constexpr std::uint8_t kUTestFrAct = 0x40;
constexpr std::uint8_t kUTestFrCon = 0x80;

std::uint16_t readLe16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0]) |
        (static_cast<std::uint16_t>(data[1]) << 8));
}

std::uint32_t readLe24(const std::uint8_t* data) noexcept {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8) |
           (static_cast<std::uint32_t>(data[2]) << 16);
}

std::optional<Frame> fail(Error* error, ErrorCode code, std::size_t offset,
                          std::string message) {
    if (error != nullptr) {
        *error = Error{code, offset, std::move(message)};
    }
    return std::nullopt;
}

struct TypeSpec {
    std::uint8_t payloadSize = 0;
    bool cp56Time2a = false;
};

std::optional<TypeSpec> typeSpec(std::uint8_t type) {
    switch (type) {
        case type_id::M_SP_NA_1: return TypeSpec{1, false};
        case type_id::M_SP_TA_1: return TypeSpec{4, false};
        case type_id::M_DP_NA_1: return TypeSpec{1, false};
        case type_id::M_DP_TA_1: return TypeSpec{4, false};
        case type_id::M_ST_NA_1: return TypeSpec{2, false};
        case type_id::M_ST_TA_1: return TypeSpec{5, false};
        case type_id::M_BO_NA_1: return TypeSpec{5, false};
        case type_id::M_BO_TA_1: return TypeSpec{8, false};
        case type_id::M_ME_NA_1: return TypeSpec{3, false};
        case type_id::M_ME_TA_1: return TypeSpec{6, false};
        case type_id::M_ME_NB_1: return TypeSpec{3, false};
        case type_id::M_ME_TB_1: return TypeSpec{6, false};
        case type_id::M_ME_NC_1: return TypeSpec{5, false};
        case type_id::M_ME_TC_1: return TypeSpec{8, false};
        case type_id::M_IT_NA_1: return TypeSpec{5, false};
        case type_id::M_IT_TA_1: return TypeSpec{8, false};
        case 20: return TypeSpec{3, false};
        case type_id::M_ME_ND_1: return TypeSpec{2, false};
        case type_id::M_SP_TB_1: return TypeSpec{8, true};
        case type_id::M_DP_TB_1: return TypeSpec{8, true};
        case type_id::M_ST_TB_1: return TypeSpec{9, true};
        case type_id::M_BO_TB_1: return TypeSpec{12, true};
        case type_id::M_ME_TD_1: return TypeSpec{10, true};
        case type_id::M_ME_TE_1: return TypeSpec{10, true};
        case type_id::M_ME_TF_1: return TypeSpec{12, true};
        case type_id::M_IT_TB_1: return TypeSpec{12, true};
        case type_id::C_SC_NA_1: return TypeSpec{1, false};
        case type_id::C_DC_NA_1: return TypeSpec{1, false};
        case type_id::C_RC_NA_1: return TypeSpec{1, false};
        case type_id::C_SE_NA_1: return TypeSpec{3, false};
        case type_id::C_SE_NB_1: return TypeSpec{3, false};
        case type_id::C_SE_NC_1: return TypeSpec{5, false};
        case type_id::C_BO_NA_1: return TypeSpec{4, false};
        case type_id::C_SC_TA_1: return TypeSpec{8, true};
        case type_id::C_DC_TA_1: return TypeSpec{8, true};
        case type_id::C_RC_TA_1: return TypeSpec{8, true};
        case type_id::C_SE_TA_1: return TypeSpec{10, true};
        case type_id::C_SE_TB_1: return TypeSpec{10, true};
        case type_id::C_SE_TC_1: return TypeSpec{12, true};
        case type_id::C_BO_TA_1: return TypeSpec{11, true};
        case type_id::M_EI_NA_1: return TypeSpec{1, false};
        case type_id::C_IC_NA_1: return TypeSpec{1, false};
        case type_id::C_CI_NA_1: return TypeSpec{1, false};
        case type_id::C_RD_NA_1: return TypeSpec{0, false};
        case type_id::C_CS_NA_1: return TypeSpec{7, true};
        case type_id::C_TS_NA_1: return TypeSpec{2, false};
        case type_id::C_RP_NA_1: return TypeSpec{1, false};
        case type_id::C_CD_NA_1: return TypeSpec{2, false};
        case type_id::C_TS_TA_1: return TypeSpec{9, true};
        default: return std::nullopt;
    }
}

bool validateCp56Time2a(const std::uint8_t* time, std::size_t offset,
                        Error* error) {
    const auto reject = [&](std::size_t fieldOffset, const char* message) {
        if (error != nullptr) {
            *error = Error{ErrorCode::InvalidCp56Time2a, fieldOffset, message};
        }
        return false;
    };

    const std::uint16_t milliseconds = readLe16(time);
    if (milliseconds > 59999U) {
        return reject(offset, "CP56Time2a milliseconds outside 0..59999");
    }

    const std::uint8_t minute = time[2];
    if ((minute & 0x80U) != 0U) {
        return reject(offset + 2, "CP56Time2a minute has IV set");
    }
    if ((minute & 0x3FU) > 59U) {
        return reject(offset + 2, "CP56Time2a minute outside 0..59");
    }

    const std::uint8_t hour = time[3];
    if ((hour & 0x60U) != 0U) {
        return reject(offset + 3, "CP56Time2a hour has reserved bits set");
    }
    if ((hour & 0x1FU) > 23U) {
        return reject(offset + 3, "CP56Time2a hour outside 0..23");
    }

    const std::uint8_t day = time[4];
    const std::uint8_t dayOfMonth = static_cast<std::uint8_t>(day & 0x1FU);
    if (dayOfMonth == 0U || dayOfMonth > 31U) {
        return reject(offset + 4, "CP56Time2a day outside 1..31");
    }

    const std::uint8_t month = time[5];
    if ((month & 0xF0U) != 0U) {
        return reject(offset + 5, "CP56Time2a month has reserved bits set");
    }
    if ((month & 0x0FU) == 0U || (month & 0x0FU) > 12U) {
        return reject(offset + 5, "CP56Time2a month outside 1..12");
    }

    const std::uint8_t year = time[6];
    if ((year & 0x80U) != 0U || (year & 0x7FU) > 99U) {
        return reject(offset + 6, "CP56Time2a year outside 0..99");
    }

    return true;
}

std::optional<Asdu> parseAsdu(std::string_view apdu, std::size_t begin,
                              std::size_t end, Error* error) {
    if (end - begin < 6U) {
        fail(error, ErrorCode::TruncatedAsduHeader, begin,
             "ASDU header requires Type ID, VSQ, COT and COA");
        return std::nullopt;
    }

    Asdu asdu;
    const std::uint8_t* apduBytes =
        reinterpret_cast<const std::uint8_t*>(apdu.data());
    asdu.type = apdu[begin];
    const std::uint8_t vsq = apdu[begin + 1];
    asdu.sequential = (vsq & 0x80U) != 0U;
    asdu.objectCount = static_cast<std::uint8_t>(vsq & 0x7FU);
    if (asdu.objectCount == 0U) {
        fail(error, ErrorCode::InvalidVsq, begin + 1,
             "VSQ object count must not be zero");
        return std::nullopt;
    }

    const std::uint16_t cotRaw = readLe16(apduBytes + begin + 2);
    asdu.cot.cause = static_cast<std::uint8_t>(cotRaw & 0x3FU);
    asdu.cot.negative = (cotRaw & 0x40U) != 0U;
    asdu.cot.test = (cotRaw & 0x80U) != 0U;
    asdu.cot.originatorAddress =
        static_cast<std::uint8_t>((cotRaw >> 8U) & 0xFFU);
    asdu.commonAddress = readLe16(apduBytes + begin + 4);

    const auto spec = typeSpec(asdu.type);
    if (!spec.has_value()) {
        fail(error, ErrorCode::UnsupportedTypeId, begin,
             "Type ID is reserved or unsupported: " +
                 std::to_string(static_cast<unsigned>(asdu.type)));
        return std::nullopt;
    }

    std::size_t cursor = begin + 6U;
    asdu.objects.reserve(asdu.objectCount);

    if (asdu.sequential) {
        if (end - cursor < 3U) {
            fail(error, ErrorCode::TruncatedInformationObject, cursor,
                 "sequential ASDU is missing its first IOA");
            return std::nullopt;
        }
        const std::uint32_t firstIoa = readLe24(apduBytes + cursor);
        cursor += 3U;

        for (std::uint8_t i = 0; i < asdu.objectCount; ++i) {
            if (end - cursor < spec->payloadSize) {
                fail(error, ErrorCode::TruncatedInformationObject, cursor,
                     "sequential information object payload is truncated");
                return std::nullopt;
            }
            if (static_cast<std::uint64_t>(firstIoa) + i > 0xFFFFFFULL) {
                fail(error, ErrorCode::InformationObjectAddressOverflow,
                     cursor - 3U,
                     "sequential IOA exceeds the 24-bit address space");
                return std::nullopt;
            }

            if (spec->cp56Time2a &&
                !validateCp56Time2a(
                    apduBytes + cursor + spec->payloadSize - 7U,
                    cursor + spec->payloadSize - 7U, error)) {
                return std::nullopt;
            }

            InformationObject object;
            object.ioa = firstIoa + i;
            object.payload.assign(
                apduBytes + cursor,
                apduBytes + cursor + spec->payloadSize);
            asdu.objects.push_back(std::move(object));
            cursor += spec->payloadSize;
        }
    } else {
        for (std::uint8_t i = 0; i < asdu.objectCount; ++i) {
            const std::size_t objectSize = 3U + spec->payloadSize;
            if (end - cursor < objectSize) {
                fail(error, ErrorCode::TruncatedInformationObject, cursor,
                     "information object IOA or payload is truncated");
                return std::nullopt;
            }

            InformationObject object;
            object.ioa = readLe24(apduBytes + cursor);
            cursor += 3U;
            if (spec->cp56Time2a &&
                !validateCp56Time2a(
                    apduBytes + cursor + spec->payloadSize - 7U,
                    cursor + spec->payloadSize - 7U, error)) {
                return std::nullopt;
            }
            object.payload.assign(
                apduBytes + cursor,
                apduBytes + cursor + spec->payloadSize);
            cursor += spec->payloadSize;
            asdu.objects.push_back(std::move(object));
        }
    }

    if (cursor != end) {
        fail(error, ErrorCode::TrailingAsduData, cursor,
             "ASDU contains trailing bytes after " +
                 std::to_string(asdu.objectCount) + " information object(s)");
        return std::nullopt;
    }

    return asdu;
}

std::uint16_t sequenceDistance(std::uint16_t base,
                               std::uint16_t value) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint32_t>(value) + kSequenceModulo -
         static_cast<std::uint32_t>(base)) %
        kSequenceModulo);
}

struct DirectionState {
    std::uint16_t nextNs = 0;
    std::uint16_t ackBase = 0;
    std::uint16_t outstanding = 0;
};

struct SelectKey {
    std::uint8_t type = 0;
    std::uint32_t ioa = 0;
    std::uint8_t qualifier = 0;

    bool operator==(const SelectKey& other) const noexcept {
        return type == other.type && ioa == other.ioa &&
               qualifier == other.qualifier;
    }
};

struct SelectKeyHash {
    std::size_t operator()(const SelectKey& key) const noexcept {
        std::size_t h = static_cast<std::size_t>(key.type);
        h = h * 131U + static_cast<std::size_t>(key.ioa);
        h = h * 131U + static_cast<std::size_t>(key.qualifier);
        return h;
    }
};

struct PendingSelect {
    SessionArbiter::TimePoint selectedAt{};
    SessionArbiter::TimePoint confirmedAt{};
    bool confirmed = false;
};

struct LinkState {
    std::array<DirectionState, 2> directions{};
    std::unordered_map<SelectKey, PendingSelect, SelectKeyHash> selects;
};

bool validateAcknowledgement(const DirectionState& state, std::uint16_t nr,
                             std::uint16_t& acknowledged, Error& error) {
    if (state.outstanding == 0U) {
        if (nr != state.nextNs) {
            error = Error{ErrorCode::InvalidAcknowledgement, 0,
                          "N(R) acknowledges frames that were not sent"};
            return false;
        }
        acknowledged = 0;
        return true;
    }

    acknowledged = sequenceDistance(state.ackBase, nr);
    if (acknowledged > state.outstanding) {
        error = Error{ErrorCode::InvalidAcknowledgement, 0,
                      "N(R) advances beyond the outstanding send window"};
        return false;
    }
    return true;
}

DirectionState applyAcknowledgement(DirectionState state,
                                   std::uint16_t nr,
                                   std::uint16_t acknowledged) noexcept {
    state.outstanding =
        static_cast<std::uint16_t>(state.outstanding - acknowledged);
    state.ackBase = nr;
    return state;
}

AuditResult acceptedResult() {
    AuditResult result;
    result.accepted = true;
    return result;
}

AuditResult rejectedResult(ErrorCode code, std::string message,
                           std::size_t offset = 0) {
    AuditResult result;
    result.accepted = false;
    result.code = code;
    result.offset = offset;
    result.message = std::move(message);
    return result;
}

bool isSelectExpired(const PendingSelect& pending, SessionConfig config,
                     SessionArbiter::TimePoint now) {
    const auto& anchor =
        pending.confirmed ? pending.confirmedAt : pending.selectedAt;
    return now > anchor + config.sboTimeout;
}

}  // namespace

bool isSboCommandType(std::uint8_t type) noexcept {
    return type == type_id::C_SC_NA_1 || type == type_id::C_DC_NA_1 ||
           type == type_id::C_SC_TA_1 || type == type_id::C_DC_TA_1;
}

std::optional<CommandInfo> commandInfo(const InformationObject& object) {
    if (object.payload.empty()) {
        return std::nullopt;
    }

    CommandInfo info;
    info.select = (object.payload[0] & 0x80U) != 0U;
    info.qualifier = static_cast<std::uint8_t>(object.payload[0] & 0x7FU);
    return info;
}

std::optional<Frame> decode(std::string_view apdu, Error* error) {
    if (error != nullptr) {
        *error = Error{};
    }

    if (apdu.empty()) {
        return fail(error, ErrorCode::EmptyFrame, 0, "APDU is empty");
    }
    if (apdu.size() < 2U) {
        return fail(error, ErrorCode::TruncatedFrame, 0,
                    "APDU is missing its length octet");
    }
    if (static_cast<std::uint8_t>(apdu[0]) != 0x68U) {
        return fail(error, ErrorCode::InvalidStartByte, 0,
                    "APDU start byte is not 0x68");
    }

    const std::size_t declaredLength =
        static_cast<std::size_t>(static_cast<std::uint8_t>(apdu[1]));
    if (declaredLength < kMinApduLength ||
        declaredLength > kMaxApduLength) {
        return fail(error, ErrorCode::InvalidApduLength, 1,
                    "APDU length is outside 4..253");
    }

    const std::size_t expectedSize = declaredLength + 2U;
    if (apdu.size() != expectedSize) {
        return fail(error, ErrorCode::ApduLengthMismatch, 1,
                    "declared APDU length does not match buffer size");
    }

    const std::uint8_t* control =
        reinterpret_cast<const std::uint8_t*>(apdu.data()) + 2U;
    Frame frame;

    if ((control[0] & 0x01U) == 0U) {
        frame.kind = FrameKind::IFrame;
        if ((control[2] & 0x01U) != 0U) {
            return fail(error, ErrorCode::InvalidIFrameControl, 4,
                        "I-frame N(R) reserved bit is set");
        }
        frame.sendSequence =
            static_cast<std::uint16_t>(readLe16(control) >> 1U);
        frame.receiveSequence =
            static_cast<std::uint16_t>(readLe16(control + 2) >> 1U);

        if (declaredLength < 10U) {
            return fail(error, ErrorCode::MissingAsdu, 6,
                        "I-frame does not contain a complete ASDU header");
        }

        const auto asdu = parseAsdu(apdu, 6U, expectedSize, error);
        if (!asdu.has_value()) {
            return std::nullopt;
        }
        frame.asdu = *asdu;
        return frame;
    }

    if ((control[0] & 0x03U) == 0x01U) {
        frame.kind = FrameKind::SFrame;
        if (control[0] != 0x01U || control[1] != 0x00U) {
            return fail(error, ErrorCode::InvalidSFrameControl, 2,
                        "S-frame first two control octets must be 01 00");
        }
        if ((control[2] & 0x01U) != 0U) {
            return fail(error, ErrorCode::InvalidSFrameControl, 4,
                        "S-frame N(R) reserved bit is set");
        }
        if (declaredLength != 4U) {
            return fail(error, ErrorCode::AsduOnSFrame, 6,
                        "S-frame must not carry an ASDU");
        }
        frame.receiveSequence =
            static_cast<std::uint16_t>(readLe16(control + 2) >> 1U);
        return frame;
    }

    frame.kind = FrameKind::UFrame;
    if (control[1] != 0x00U || control[2] != 0x00U ||
        control[3] != 0x00U) {
        return fail(error, ErrorCode::InvalidUFrameControl, 3,
                    "U-frame high control octets must be zero");
    }

    const std::uint8_t functionBits =
        static_cast<std::uint8_t>(control[0] & 0xFCU);
    switch (functionBits) {
        case kUStartDtAct: frame.uFunction = UFunction::StartDtAct; break;
        case kUStartDtCon: frame.uFunction = UFunction::StartDtCon; break;
        case kUStopDtAct: frame.uFunction = UFunction::StopDtAct; break;
        case kUStopDtCon: frame.uFunction = UFunction::StopDtCon; break;
        case kUTestFrAct: frame.uFunction = UFunction::TestFrAct; break;
        case kUTestFrCon: frame.uFunction = UFunction::TestFrCon; break;
        default:
            return fail(error, ErrorCode::InvalidUFrameControl, 2,
                        "U-frame must set exactly one activation/confirm bit");
    }

    if (declaredLength != 4U) {
        return fail(error, ErrorCode::AsduOnUFrame, 6,
                    "U-frame must not carry an ASDU");
    }
    return frame;
}

std::optional<Frame> decode(const std::vector<std::uint8_t>& apdu,
                            Error* error) {
    if (apdu.empty()) {
        return decode(std::string_view{}, error);
    }
    return decode(
        std::string_view(reinterpret_cast<const char*>(apdu.data()),
                         apdu.size()),
        error);
}

struct SessionArbiter::Impl {
    std::string clientId;
    SessionConfig config;
    bool started = false;
    std::unordered_map<std::uint16_t, LinkState> links;

    struct CommandMatch {
        bool any = false;
        bool unconfirmed = false;
        bool expired = false;
        bool parameterMismatch = false;
    };

    static std::size_t directionIndex(Direction direction) noexcept {
        return static_cast<std::size_t>(direction);
    }

    AuditResult handleSbo(const Frame& frame, Direction direction,
                          std::uint16_t commonAddress, TimePoint now) {
        const Asdu& asdu = *frame.asdu;
        if (!isSboCommandType(asdu.type)) {
            return acceptedResult();
        }

        if (asdu.objectCount != 1U || asdu.objects.size() != 1U ||
            asdu.sequential) {
            return rejectedResult(
                ErrorCode::CommandObjectCountInvalid,
                "SBO command ASDU must contain exactly one discrete object");
        }
        if (direction != Direction::MasterToStation &&
            asdu.cot.cause != 7U && asdu.cot.cause != 10U) {
            return rejectedResult(
                ErrorCode::CommandDirectionForbidden,
                "SBO commands are only accepted in the master-to-station "
                "direction");
        }
        if (direction != Direction::MasterToStation) {
            return acceptedResult();
        }
        if (asdu.cot.cause != 6U) {
            return rejectedResult(
                ErrorCode::InvalidCommandCause,
                "SBO command Cause of Transmission must be ACTIVATION(6)");
        }

        const auto command = commandInfo(asdu.objects.front());
        if (!command.has_value()) {
            return rejectedResult(ErrorCode::TruncatedInformationObject,
                                  "SBO command payload is empty");
        }

        auto& link = links[commonAddress];
        const SelectKey key{asdu.type, asdu.objects.front().ioa,
                            command->qualifier};
        if (command->select) {
            for (auto it = link.selects.begin(); it != link.selects.end();) {
                if (it->first.type == key.type && it->first.ioa == key.ioa) {
                    it = link.selects.erase(it);
                } else {
                    ++it;
                }
            }
            PendingSelect pending;
            pending.selectedAt = now;
            link.selects[key] = pending;
            return acceptedResult();
        }

        const auto exact = link.selects.find(key);
        if (exact != link.selects.end()) {
            if (isSelectExpired(exact->second, config, now)) {
                link.selects.erase(exact);
                return rejectedResult(
                    ErrorCode::SelectTimeout,
                    "SBO selection expired before execution");
            }
            if (!exact->second.confirmed) {
                return rejectedResult(
                    ErrorCode::ExecuteBeforeConfirm,
                    "SBO execution arrived before ACTCON confirmation");
            }

            link.selects.erase(exact);
            return acceptedResult();
        }

        CommandMatch match;
        for (const auto& entry : link.selects) {
            if (entry.first.type != key.type || entry.first.ioa != key.ioa) {
                continue;
            }
            match.any = true;
            if (isSelectExpired(entry.second, config, now)) {
                match.expired = true;
            } else if (!entry.second.confirmed) {
                match.unconfirmed = true;
            } else {
                match.parameterMismatch = true;
            }
        }

        if (match.unconfirmed) {
            return rejectedResult(
                ErrorCode::ExecuteBeforeConfirm,
                "SBO execution arrived before ACTCON confirmation");
        }
        if (match.expired) {
            return rejectedResult(ErrorCode::SelectTimeout,
                                  "SBO selection expired before execution");
        }
        if (match.parameterMismatch || match.any) {
            return rejectedResult(
                ErrorCode::SelectParameterMismatch,
                "SBO execution changed IOA/type/QOC parameters");
        }
        return rejectedResult(
            ErrorCode::DirectExecute,
            "SBO execution was sent without a prior select");
    }

    void handleConfirmation(const Frame& frame, Direction direction,
                            std::uint16_t commonAddress, TimePoint now) {
        if (direction != Direction::StationToMaster || !frame.asdu.has_value()) {
            return;
        }

        const Asdu& asdu = *frame.asdu;
        if (!isSboCommandType(asdu.type) || asdu.cot.cause != 7U ||
            asdu.objectCount != 1U || asdu.objects.size() != 1U ||
            asdu.sequential) {
            return;
        }

        const auto command = commandInfo(asdu.objects.front());
        if (!command.has_value()) {
            return;
        }

        auto linkIt = links.find(commonAddress);
        if (linkIt == links.end()) {
            return;
        }

        SelectKey key{asdu.type, asdu.objects.front().ioa, command->qualifier};
        auto pendingIt = linkIt->second.selects.find(key);
        if (pendingIt == linkIt->second.selects.end()) {
            return;
        }

        if (!pendingIt->second.confirmed &&
            isSelectExpired(pendingIt->second, config, now)) {
            linkIt->second.selects.erase(pendingIt);
            return;
        }

        if (asdu.cot.negative) {
            linkIt->second.selects.erase(pendingIt);
            return;
        }

        pendingIt->second.confirmed = true;
        pendingIt->second.confirmedAt = now;
    }
};

SessionArbiter::SessionArbiter(std::string clientId, SessionConfig config)
    : impl_(std::make_unique<Impl>()) {
    if (config.k == 0U || config.k > kSequenceModulo - 1U) {
        throw std::invalid_argument("session k must be in 1..32767");
    }
    if (config.w == 0U || config.w > kSequenceModulo - 1U) {
        throw std::invalid_argument("session w must be in 1..32767");
    }
    if (config.sboTimeout.count() < 0) {
        throw std::invalid_argument("SBO timeout must not be negative");
    }

    impl_->clientId = std::move(clientId);
    impl_->config = config;
}

SessionArbiter::~SessionArbiter() = default;
SessionArbiter::SessionArbiter(SessionArbiter&&) noexcept = default;
SessionArbiter& SessionArbiter::operator=(SessionArbiter&&) noexcept =
    default;

AuditResult SessionArbiter::process(const Frame& frame, Direction direction,
                                    TimePoint now) {
    if (direction != Direction::MasterToStation &&
        direction != Direction::StationToMaster) {
        return rejectedResult(ErrorCode::InvalidDirection,
                              "direction is outside the IEC-104 enum");
    }

    if (frame.kind == FrameKind::UFrame) {
        if (frame.asdu.has_value()) {
            return rejectedResult(ErrorCode::AsduOnUFrame,
                                  "U-frame must not carry an ASDU");
        }

        switch (frame.uFunction) {
            case UFunction::StartDtCon:
                impl_->started = true;
                break;
            case UFunction::StopDtAct:
            case UFunction::StopDtCon:
                impl_->started = false;
                for (auto& entry : impl_->links) {
                    entry.second.selects.clear();
                }
                break;
            case UFunction::StartDtAct:
            case UFunction::TestFrAct:
            case UFunction::TestFrCon:
                break;
            default:
                return rejectedResult(ErrorCode::InvalidUFrameControl,
                                      "unknown U-frame function");
        }
        return acceptedResult();
    }

    if (frame.kind == FrameKind::SFrame) {
        if (frame.asdu.has_value()) {
            return rejectedResult(ErrorCode::AsduOnSFrame,
                                  "S-frame must not carry an ASDU");
        }

        const std::size_t acknowledgingDirection =
            1U - Impl::directionIndex(direction);

        if (impl_->links.empty() && frame.receiveSequence != 0U) {
            return rejectedResult(
                ErrorCode::InvalidAcknowledgement,
                "N(R) acknowledges frames that were not sent");
        }

        std::vector<std::pair<std::uint16_t, std::uint16_t>> acknowledgements;
        acknowledgements.reserve(impl_->links.size());
        for (const auto& entry : impl_->links) {
            const DirectionState& target =
                entry.second.directions[acknowledgingDirection];
            std::uint16_t acknowledged = 0;
            Error validation;
            if (!validateAcknowledgement(target, frame.receiveSequence,
                                         acknowledged, validation)) {
                return rejectedResult(validation.code, validation.message,
                                      validation.offset);
            }
            acknowledgements.emplace_back(entry.first, acknowledged);
        }
        for (const auto& acknowledgement : acknowledgements) {
            auto& target =
                impl_->links.at(acknowledgement.first)
                    .directions[acknowledgingDirection];
            target = applyAcknowledgement(target, frame.receiveSequence,
                                          acknowledgement.second);
        }
        return acceptedResult();
    }

    if (!frame.asdu.has_value()) {
        return rejectedResult(ErrorCode::MissingAsdu,
                              "I-frame must carry an ASDU");
    }
    if (!impl_->started) {
        return rejectedResult(
            ErrorCode::SessionNotStarted,
            "I-frame received before STARTDT_CON");
    }

    const Asdu& asdu = *frame.asdu;
    const std::size_t senderIndex = Impl::directionIndex(direction);
    const std::size_t receiverIndex = 1U - senderIndex;

    auto linkIt = impl_->links.find(asdu.commonAddress);
    LinkState freshLink;
    LinkState& link =
        linkIt == impl_->links.end() ? freshLink : linkIt->second;
    DirectionState& sender = link.directions[senderIndex];
    DirectionState& receiver = link.directions[receiverIndex];

    if (sender.nextNs != frame.sendSequence) {
        return rejectedResult(
            ErrorCode::SequenceReplay,
            "N(S) is not the next 15-bit sequence number; replay, reorder "
            "or sequence jump rejected");
    }

    std::uint16_t acknowledged = 0;
    Error validation;
    if (!validateAcknowledgement(receiver, frame.receiveSequence,
                                 acknowledged, validation)) {
        return rejectedResult(validation.code, validation.message,
                              validation.offset);
    }

    const std::uint16_t outstandingAfterSend =
        static_cast<std::uint16_t>(sender.outstanding + 1U);
    if (outstandingAfterSend > impl_->config.k) {
        return rejectedResult(
            ErrorCode::SendWindowExceeded,
            "unacknowledged I-frame count exceeds configured k");
    }
    if (outstandingAfterSend > impl_->config.w) {
        return rejectedResult(
            ErrorCode::ReceiveWindowExceeded,
            "peer has not acknowledged w received I-frames");
    }

    receiver = applyAcknowledgement(receiver, frame.receiveSequence,
                                    acknowledged);
    sender.nextNs = static_cast<std::uint16_t>(
        (static_cast<std::uint32_t>(frame.sendSequence) + 1U) %
        kSequenceModulo);
    sender.outstanding = outstandingAfterSend;

    if (linkIt == impl_->links.end()) {
        linkIt = impl_->links.emplace(asdu.commonAddress, std::move(link))
                     .first;
    }

    impl_->handleConfirmation(frame, direction, asdu.commonAddress, now);

    return impl_->handleSbo(frame, direction, asdu.commonAddress, now);
}

AuditResult SessionArbiter::inspect(std::string_view apdu,
                                    Direction direction, TimePoint now) {
    Error error;
    const auto frame = decode(apdu, &error);
    if (!frame.has_value()) {
        return rejectedResult(error.code, error.message, error.offset);
    }
    return process(*frame, direction, now);
}

AuditResult SessionArbiter::inspect(const std::vector<std::uint8_t>& apdu,
                                    Direction direction, TimePoint now) {
    if (apdu.empty()) {
        return inspect(std::string_view{}, direction, now);
    }
    return inspect(
        std::string_view(reinterpret_cast<const char*>(apdu.data()),
                         apdu.size()),
        direction, now);
}

const std::string& SessionArbiter::clientId() const noexcept {
    return impl_->clientId;
}

const SessionConfig& SessionArbiter::config() const noexcept {
    return impl_->config;
}

bool SessionArbiter::trafficStarted() const noexcept {
    return impl_->started;
}

void SessionArbiter::reset() {
    impl_->started = false;
    impl_->links.clear();
}

}  // namespace iec104
