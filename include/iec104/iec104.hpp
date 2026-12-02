#ifndef IEC104_GUARD_IEC104_HPP
#define IEC104_GUARD_IEC104_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace iec104 {

inline constexpr std::size_t kMinApduLength = 4;
inline constexpr std::size_t kMaxApduLength = 253;
inline constexpr std::uint16_t kSequenceModulo = 32768;

namespace type_id {
inline constexpr std::uint8_t M_SP_NA_1 = 1;
inline constexpr std::uint8_t M_SP_TA_1 = 2;
inline constexpr std::uint8_t M_DP_NA_1 = 3;
inline constexpr std::uint8_t M_DP_TA_1 = 4;
inline constexpr std::uint8_t M_ST_NA_1 = 5;
inline constexpr std::uint8_t M_ST_TA_1 = 6;
inline constexpr std::uint8_t M_BO_NA_1 = 7;
inline constexpr std::uint8_t M_BO_TA_1 = 8;
inline constexpr std::uint8_t M_ME_NA_1 = 9;
inline constexpr std::uint8_t M_ME_TA_1 = 10;
inline constexpr std::uint8_t M_ME_NB_1 = 11;
inline constexpr std::uint8_t M_ME_TB_1 = 12;
inline constexpr std::uint8_t M_ME_NC_1 = 13;
inline constexpr std::uint8_t M_ME_TC_1 = 14;
inline constexpr std::uint8_t M_IT_NA_1 = 15;
inline constexpr std::uint8_t M_IT_TA_1 = 16;
inline constexpr std::uint8_t M_ME_ND_1 = 21;
inline constexpr std::uint8_t M_SP_TB_1 = 30;
inline constexpr std::uint8_t M_DP_TB_1 = 31;
inline constexpr std::uint8_t M_ST_TB_1 = 32;
inline constexpr std::uint8_t M_BO_TB_1 = 33;
inline constexpr std::uint8_t M_ME_TD_1 = 34;
inline constexpr std::uint8_t M_ME_TE_1 = 35;
inline constexpr std::uint8_t M_ME_TF_1 = 36;
inline constexpr std::uint8_t M_IT_TB_1 = 37;
inline constexpr std::uint8_t C_SC_NA_1 = 45;
inline constexpr std::uint8_t C_DC_NA_1 = 46;
inline constexpr std::uint8_t C_RC_NA_1 = 47;
inline constexpr std::uint8_t C_SE_NA_1 = 48;
inline constexpr std::uint8_t C_SE_NB_1 = 49;
inline constexpr std::uint8_t C_SE_NC_1 = 50;
inline constexpr std::uint8_t C_BO_NA_1 = 51;
inline constexpr std::uint8_t C_SC_TA_1 = 58;
inline constexpr std::uint8_t C_DC_TA_1 = 59;
inline constexpr std::uint8_t C_RC_TA_1 = 60;
inline constexpr std::uint8_t C_SE_TA_1 = 61;
inline constexpr std::uint8_t C_SE_TB_1 = 62;
inline constexpr std::uint8_t C_SE_TC_1 = 63;
inline constexpr std::uint8_t C_BO_TA_1 = 64;
inline constexpr std::uint8_t M_EI_NA_1 = 70;
inline constexpr std::uint8_t C_IC_NA_1 = 100;
inline constexpr std::uint8_t C_CI_NA_1 = 101;
inline constexpr std::uint8_t C_RD_NA_1 = 102;
inline constexpr std::uint8_t C_CS_NA_1 = 103;
inline constexpr std::uint8_t C_TS_NA_1 = 104;
inline constexpr std::uint8_t C_RP_NA_1 = 105;
inline constexpr std::uint8_t C_CD_NA_1 = 106;
inline constexpr std::uint8_t C_TS_TA_1 = 107;
}  // namespace type_id

enum class FrameKind : std::uint8_t {
    IFrame,
    SFrame,
    UFrame,
};

enum class UFunction : std::uint8_t {
    StartDtAct,
    StartDtCon,
    StopDtAct,
    StopDtCon,
    TestFrAct,
    TestFrCon,
};

enum class Direction : std::uint8_t {
    MasterToStation = 0,
    StationToMaster = 1,
};

enum class ErrorCode : std::uint8_t {
    None = 0,

    EmptyFrame,
    TruncatedFrame,
    InvalidStartByte,
    InvalidApduLength,
    ApduLengthMismatch,
    InvalidControlFormat,
    InvalidIFrameControl,
    InvalidSFrameControl,
    InvalidUFrameControl,
    InvalidDirection,
    AsduOnSFrame,
    AsduOnUFrame,

    MissingAsdu,
    TruncatedAsduHeader,
    UnsupportedTypeId,
    InvalidVsq,
    TruncatedInformationObject,
    InformationObjectAddressOverflow,
    TrailingAsduData,
    InvalidCp56Time2a,

    SessionNotStarted,
    SequenceReplay,
    SendWindowExceeded,
    ReceiveWindowExceeded,
    InvalidAcknowledgement,
    CommandDirectionForbidden,
    CommandObjectCountInvalid,
    InvalidCommandCause,
    DirectExecute,
    ExecuteBeforeConfirm,
    SelectParameterMismatch,
    SelectTimeout,
};

struct Error {
    ErrorCode code = ErrorCode::None;
    std::size_t offset = 0;
    std::string message;

    explicit operator bool() const noexcept { return code != ErrorCode::None; }
};

struct CauseOfTransmission {
    std::uint8_t cause = 0;
    bool negative = false;
    bool test = false;
    std::uint8_t originatorAddress = 0;
};

struct InformationObject {
    std::uint32_t ioa = 0;
    std::vector<std::uint8_t> payload;
};

struct Asdu {
    std::uint8_t type = 0;
    bool sequential = false;
    std::uint8_t objectCount = 0;
    CauseOfTransmission cot;
    std::uint16_t commonAddress = 0;
    std::vector<InformationObject> objects;
};

struct Frame {
    FrameKind kind = FrameKind::IFrame;
    std::uint16_t sendSequence = 0;
    std::uint16_t receiveSequence = 0;
    UFunction uFunction = UFunction::StartDtAct;
    std::optional<Asdu> asdu;
};

struct CommandInfo {
    bool select = false;
    std::uint8_t qualifier = 0;
};

bool isSboCommandType(std::uint8_t type) noexcept;

std::optional<CommandInfo> commandInfo(const InformationObject& object);

std::optional<Frame> decode(std::string_view apdu, Error* error = nullptr);
std::optional<Frame> decode(const std::vector<std::uint8_t>& apdu,
                            Error* error = nullptr);

struct SessionConfig {
    std::uint16_t k = 12;
    std::uint16_t w = 8;
    std::chrono::milliseconds sboTimeout{5000};
};

struct AuditResult {
    bool accepted = false;
    ErrorCode code = ErrorCode::None;
    std::size_t offset = 0;
    std::string message;

    explicit operator bool() const noexcept { return accepted; }
};

class SessionArbiter {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    explicit SessionArbiter(std::string clientId, SessionConfig config = {});
    ~SessionArbiter();

    SessionArbiter(SessionArbiter&&) noexcept;
    SessionArbiter& operator=(SessionArbiter&&) noexcept;
    SessionArbiter(const SessionArbiter&) = delete;
    SessionArbiter& operator=(const SessionArbiter&) = delete;

    AuditResult process(const Frame& frame, Direction direction,
                        TimePoint now = Clock::now());
    AuditResult inspect(std::string_view apdu, Direction direction,
                        TimePoint now = Clock::now());
    AuditResult inspect(const std::vector<std::uint8_t>& apdu,
                        Direction direction, TimePoint now = Clock::now());

    const std::string& clientId() const noexcept;
    const SessionConfig& config() const noexcept;
    bool trafficStarted() const noexcept;
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace iec104

#endif  // IEC104_GUARD_IEC104_HPP
