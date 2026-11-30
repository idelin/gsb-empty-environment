#pragma once

#include "iscsi/byte_order.hpp"
#include "iscsi/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace iscsi {

struct Pdu {
    Opcode opcode = Opcode::NopOut;
    bool immediate = false;

    // Byte 1.  Its meaning depends on the opcode.
    std::uint8_t flags = 0;
    // SCSI Command byte 3 (CRN).
    std::uint8_t command_reference_number = 0;
    // SCSI Response byte 3.
    std::uint8_t response = 0;
    // SCSI Data-In byte 3.
    std::uint8_t status = 0;

    std::uint64_t lun = 0;
    std::uint32_t initiator_task_tag = 0;
    std::uint32_t target_transfer_tag = 0;

    std::uint32_t stat_sn = 0;
    std::uint32_t cmd_sn = 0;
    std::uint32_t exp_cmd_sn = 0;
    std::uint32_t max_cmd_sn = 0;
    std::uint32_t exp_stat_sn = 0;

    std::uint32_t data_sn = 0;
    std::uint32_t r2t_sn = 0;
    std::uint32_t exp_data_sn = 0;
    std::uint32_t buffer_offset = 0;
    std::uint32_t residual_count = 0;
    std::uint32_t bidirectional_read_residual_count = 0;
    std::uint32_t expected_data_transfer_length = 0;
    std::uint32_t desired_data_transfer_length = 0;

    std::uint8_t reject_reason = 0;
    std::uint16_t reject_detail = 0;

    std::array<std::uint8_t, 16> cdb{};

    std::vector<std::uint8_t> additional_header;
    std::vector<std::uint8_t> data;

    // The decoded bytes are retained so that reserved bits and fields that
    // this transport layer does not interpret survive re-encoding.
    std::array<std::uint8_t, kBhsSize> raw_bhs{};
    bool has_raw_bhs = false;

    static Pdu from_bhs(const std::uint8_t* bhs);

    std::array<std::uint8_t, kBhsSize> encode_bhs() const;

    bool command_final() const noexcept;
    bool command_read() const noexcept;
    bool command_write() const noexcept;
    bool data_in_final() const noexcept;
    bool data_in_status_present() const noexcept;
    bool data_out_final() const noexcept;

    std::uint32_t declared_data_segment_length() const noexcept;
    std::uint8_t declared_ahs_length() const noexcept;

    static Pdu scsi_command(std::uint32_t initiator_task_tag,
                            std::uint32_t cmd_sn,
                            std::uint32_t exp_stat_sn,
                            std::uint32_t expected_data_transfer_length,
                            const std::array<std::uint8_t, 16>& cdb,
                            std::uint64_t lun = 0,
                            bool read = false,
                            bool write = false,
                            std::uint8_t task_attribute = 0,
                            bool immediate = false,
                            std::vector<std::uint8_t> immediate_data = {});

    static Pdu scsi_response(std::uint32_t initiator_task_tag,
                             std::uint32_t stat_sn,
                             std::uint32_t exp_cmd_sn,
                             std::uint32_t max_cmd_sn,
                             std::uint8_t status = 0,
                             std::uint8_t response = 0,
                             std::uint32_t residual_count = 0,
                             std::uint32_t exp_data_sn = 0,
                             std::vector<std::uint8_t> sense_data = {});

    static Pdu data_out(std::uint32_t initiator_task_tag,
                        std::uint32_t target_transfer_tag,
                        std::uint32_t exp_stat_sn,
                        std::uint32_t data_sn,
                        std::uint32_t buffer_offset,
                        std::vector<std::uint8_t> data,
                        std::uint64_t lun = 0,
                        bool final = false);

    static Pdu data_in(std::uint32_t initiator_task_tag,
                       std::uint32_t target_transfer_tag,
                       std::uint32_t stat_sn,
                       std::uint32_t exp_cmd_sn,
                       std::uint32_t max_cmd_sn,
                       std::uint32_t data_sn,
                       std::uint32_t buffer_offset,
                       std::vector<std::uint8_t> data,
                       bool final = false,
                       bool status_present = false,
                       std::uint8_t status = 0,
                       std::uint32_t residual_count = 0,
                       std::uint64_t lun = 0);

    static Pdu r2t(std::uint32_t initiator_task_tag,
                   std::uint32_t target_transfer_tag,
                   std::uint32_t stat_sn,
                   std::uint32_t exp_cmd_sn,
                   std::uint32_t max_cmd_sn,
                   std::uint32_t r2t_sn,
                   std::uint32_t buffer_offset,
                   std::uint32_t desired_data_transfer_length,
                   std::uint64_t lun = 0);

    static Pdu nop_out(std::uint32_t initiator_task_tag,
                       std::uint32_t target_transfer_tag,
                       std::uint32_t exp_stat_sn,
                       std::vector<std::uint8_t> data = {},
                       bool immediate = false);

    static Pdu nop_in(std::uint32_t initiator_task_tag,
                      std::uint32_t target_transfer_tag,
                      std::uint32_t stat_sn,
                      std::uint32_t exp_cmd_sn,
                      std::uint32_t max_cmd_sn,
                      std::vector<std::uint8_t> data = {});

    static Pdu reject(RejectReason reason,
                      std::uint32_t initiator_task_tag,
                      std::uint32_t stat_sn,
                      std::uint32_t exp_cmd_sn,
                      std::uint32_t max_cmd_sn,
                      std::uint16_t detail = 0,
                      std::vector<std::uint8_t> rejected_pdu = {});
};

} // namespace iscsi
