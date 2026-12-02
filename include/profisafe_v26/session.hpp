#pragma once

#include "profisafe_v26/frame.hpp"
#include "profisafe_v26/parameters.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace profisafe::v26 {

enum class Role : std::uint8_t {
    FHost,
    FDevice,
};

struct SequenceState {
    // MNR of the last fully accepted logical cycle.
    std::uint32_t committed_mnr = 0;

    // Toggle value expected on the next accepted PDU.  It is flipped only
    // after a CRC/MNR/toggle validation succeeds.
    std::uint8_t expected_toggle = 0;

    std::uint32_t next_mnr() const noexcept {
        return committed_mnr >= 0x00FFFFFFU ? 1U : committed_mnr + 1U;
    }

    void commit(std::uint32_t mnr, std::uint8_t toggle) noexcept {
        committed_mnr = mnr & 0x00FFFFFFU;
        expected_toggle = static_cast<std::uint8_t>(toggle ^ 1U);
    }

    void reset(std::uint32_t initial_mnr = 1U, std::uint8_t toggle = 0U) noexcept {
        committed_mnr = (initial_mnr == 0U ? 0x00FFFFFFU : initial_mnr - 1U) &
                        0x00FFFFFFU;
        expected_toggle = toggle & 0x01U;
    }
};

struct OutgoingOptions {
    // F-Host Control Byte commands.
    bool activate_fv = false;
    bool oa_c = false; // Explicit operator acknowledgement edge/service.
    bool r_cons_nr = false;
    bool i_par_en = false;
    bool use_to2 = false;
    bool loopcheck = false;

    // F-Device Status Byte diagnostics.
    bool fv_activated = false;
    bool wd_timeout = false;
    bool ce_crc = false;
    bool device_fault = false;
    bool cons_nr_r = false;
    bool i_par_ok = false;
};

struct AcceptResult {
    Status status;
    bool accepted = false;
    std::uint32_t mnr = 0;
    std::uint8_t toggle = 0;
    SafetyPdu pdu;
    ControlByte control;
    StatusByte status_byte;
};

// Reusable PROFIsafe V2.6 verification state machine.
//
// A channel is role-specific: FHost builds Control Bytes and verifies Status
// Bytes; FDevice builds Status Bytes and verifies Control Bytes.  Two instances
// initialized with the same sealed F-ParameterBlock form a test/embedding
// peer pair.  All fault paths latch FV_activated/acknowledgement-required;
// a cryptographically valid resynchronization only restores communication,
// while operator OA_C is required to clear the protection state.
class SafetyChannel {
public:
    SafetyChannel(FParameterBlock parameters, Role role, std::uint64_t now_ms = 0);

    const FParameterBlock& parameters() const noexcept { return parameters_; }
    Role role() const noexcept { return role_; }
    const SequenceState& sequence() const noexcept { return sequence_; }

    bool fv_activated() const noexcept { return fv_activated_; }
    bool acknowledgement_required() const noexcept { return acknowledgement_required_; }
    bool oa_request() const noexcept { return oa_request_; }
    bool communication_restored() const noexcept { return communication_restored_; }
    bool wd_timeout_latched() const noexcept { return wd_timeout_latched_; }
    bool peer_fv_activated() const noexcept { return peer_fv_activated_; }
    ResultCode last_error() const noexcept { return last_error_; }
    const std::string& last_message() const noexcept { return last_message_; }

    std::uint32_t accepted_frame_count() const noexcept { return accepted_count_; }
    std::uint32_t fault_count() const noexcept { return fault_count_; }
    std::uint64_t last_valid_time_ms() const noexcept { return last_valid_ms_; }

    // Builds one wire PDU.  Returns an empty vector for an invalid payload.
    std::vector<std::uint8_t> build_outgoing(
        const std::vector<std::uint8_t>& process_data,
        std::uint64_t now_ms,
        const OutgoingOptions& options = {});

    // Verifies length, CRC2 binding, Toggle synchronization and MNR progress,
    // then updates the safety state machine.
    AcceptResult accept_incoming(const std::vector<std::uint8_t>& frame,
                                 std::uint64_t now_ms);

    // Explicit watchdog evaluation.  Time is injected so tests and embedded
    // cycle schedulers can use a monotonic millisecond clock.
    Status tick(std::uint64_t now_ms);

    // Local operator OA_C command.  For an F-Host it arms the OA control
    // service in the next outgoing Control Byte and clears a latched local
    // FV state only after valid communication has been re-established.
    Status operator_acknowledge(std::uint64_t now_ms);

    // MNR reset service (equivalent to the controlled R_cons_nr resync path).
    void reset_sequence(std::uint32_t initial_mnr = 1,
                        std::uint8_t toggle = 0,
                        std::uint64_t now_ms = 0) noexcept;

private:
    void latch_fault(ResultCode code, std::string message, std::uint64_t now_ms);
    void latch_protection(ResultCode code, std::string message);
    bool watchdog_expired(std::uint64_t now_ms) const noexcept;
    void check_watchdog(std::uint64_t now_ms);
    std::uint8_t compose_byte(const OutgoingOptions& options,
                              std::uint8_t toggle) const;
    void handle_incoming_semantics(const AcceptResult& result,
                                  std::uint64_t now_ms);
    void clear_protection_after_ack(std::uint64_t now_ms);

    FParameterBlock parameters_;
    Role role_;
    SequenceState sequence_;

    std::uint64_t last_valid_ms_;
    std::uint64_t last_activity_ms_;

    bool fv_activated_ = false;
    bool acknowledgement_required_ = false;
    bool oa_request_ = false;
    bool communication_restored_ = false;
    bool wd_timeout_latched_ = false;
    bool peer_fv_activated_ = false;

    ResultCode last_error_ = ResultCode::Ok;
    std::string last_message_;
    std::uint32_t accepted_count_ = 0;
    std::uint32_t fault_count_ = 0;

    bool oa_c_pending_ = false;
    bool has_pending_device_response_ = false;
    std::uint8_t pending_device_toggle_ = 0;
    std::uint32_t pending_device_mnr_ = 1;
};

} // namespace profisafe::v26
