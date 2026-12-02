#pragma once

#include "profisafe_v26/crc.hpp"
#include "profisafe_v26/error.hpp"

#include <cstdint>
#include <vector>

namespace profisafe::v26 {

// Bit positions from the PROFIsafe V2 control/status byte tables in
// IEC 61784-3-3 device manuals.  Toggle_h/Toggle_d share bit 5 because the
// same octet is called Control Byte in F-Host PDUs and Status Byte in
// F-Device PDUs.
namespace control_status_bits {
constexpr std::uint8_t kLoopcheck = 0x80U;
constexpr std::uint8_t kToggleHOrD = 0x20U;
constexpr std::uint8_t kActivateFvOrFvActivated = 0x10U;
constexpr std::uint8_t kUseTo2OrWdTimeout = 0x08U;
constexpr std::uint8_t kRConsNrOrCeCrc = 0x04U;
constexpr std::uint8_t kOaReqOrDeviceFault = 0x02U;
constexpr std::uint8_t kIParEnOrIParOk = 0x01U;

// Direction-specific semantic aliases.
constexpr std::uint8_t kControlToggleH = kToggleHOrD;
constexpr std::uint8_t kControlActivateFv = kActivateFvOrFvActivated;
constexpr std::uint8_t kControlUseTo2 = kUseTo2OrWdTimeout;
constexpr std::uint8_t kControlRConsNr = kRConsNrOrCeCrc;
constexpr std::uint8_t kControlOaReq = kOaReqOrDeviceFault;
constexpr std::uint8_t kControlIParEn = kIParEnOrIParOk;

constexpr std::uint8_t kStatusConsNrR = 0x40U;
constexpr std::uint8_t kStatusToggleD = kToggleHOrD;
constexpr std::uint8_t kStatusFvActivated = kActivateFvOrFvActivated;
constexpr std::uint8_t kStatusWdTimeout = kUseTo2OrWdTimeout;
constexpr std::uint8_t kStatusCeCrc = kRConsNrOrCeCrc;
constexpr std::uint8_t kStatusDeviceFaultOrChfAckReq = kOaReqOrDeviceFault;
constexpr std::uint8_t kStatusIParOk = kIParEnOrIParOk;
} // namespace control_status_bits

struct ControlByte {
    std::uint8_t raw = 0;
    bool loopcheck = false;
    bool toggle_h = false;
    bool activate_fv = false;
    bool use_to2 = false;
    bool r_cons_nr = false;
    bool oa_req = false;
    bool i_par_en = false;
};

struct StatusByte {
    std::uint8_t raw = 0;
    bool reserved_or_loopcheck = false;
    bool cons_nr_r = false;
    bool toggle_d = false;
    bool fv_activated = false;
    bool wd_timeout = false;
    bool ce_crc = false;
    bool device_fault_or_chf_ack_req = false;
    bool i_par_ok = false;
};

struct SafetyPdu {
    std::vector<std::uint8_t> process_data;
    std::uint8_t control_status = 0;
    std::uint32_t crc2 = 0;
    CrcLength crc_length = CrcLength::Crc24;
};

class FrameCodec {
public:
    static constexpr std::size_t kMinimumProcessDataLength = 1;
    static constexpr std::size_t kMaximumProcessDataLength = 123;
    static constexpr std::size_t kShortProcessDataLimit = 12;

    static bool valid_process_data_length(std::size_t length) noexcept;

    static ControlByte parse_control_byte(std::uint8_t value) noexcept;
    static StatusByte parse_status_byte(std::uint8_t value) noexcept;

    // Builds data + control/status + big-endian CRC2.  The hidden MNR is only
    // used inside the CRC and is not appended to the returned wire bytes.
    static std::vector<std::uint8_t> encode(
        const std::vector<std::uint8_t>& process_data,
        std::uint8_t control_status,
        std::uint16_t f_par_crc,
        std::uint32_t mnr,
        CrcLength crc_length);

    // Structural decoding only.  Cryptographic/state validation is performed
    // by SafetyChannel or by calculate_crc2 comparisons.
    static Status decode(const std::vector<std::uint8_t>& frame,
                         CrcLength expected_crc_length,
                         SafetyPdu& output);

    static std::uint32_t expected_crc2(const SafetyPdu& pdu,
                                       std::uint16_t f_par_crc,
                                       std::uint32_t mnr);
};

} // namespace profisafe::v26
