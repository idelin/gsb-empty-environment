#include "iscsi/pdu.hpp"

#include <algorithm>
#include <stdexcept>

namespace iscsi {
namespace {

void validate_encoding(const Pdu& pdu) {
    if (pdu.data.size() > static_cast<std::size_t>(kMaxDataSegmentLength)) {
        throw std::length_error("iSCSI data segment exceeds 24-bit length field");
    }
    if ((pdu.additional_header.size() % 4u) != 0u) {
        throw std::length_error("iSCSI AHS must be a multiple of four bytes");
    }
    if (pdu.additional_header.size() > (255u * 4u)) {
        throw std::length_error("iSCSI AHS exceeds 8-bit length field");
    }
}

void copy_cdb(std::array<std::uint8_t, 16>& target, const std::uint8_t* source) {
    std::copy(source, source + target.size(), target.begin());
}

} // namespace

bool Pdu::command_final() const noexcept {
    return (flags & flags::kFinal) != 0u;
}

bool Pdu::command_read() const noexcept {
    return (flags & flags::kRead) != 0u;
}

bool Pdu::command_write() const noexcept {
    return (flags & flags::kWrite) != 0u;
}

bool Pdu::data_in_final() const noexcept {
    return (flags & flags::kDataInFinal) != 0u;
}

bool Pdu::data_in_status_present() const noexcept {
    return (flags & flags::kDataInStatus) != 0u;
}

bool Pdu::data_out_final() const noexcept {
    return (flags & flags::kDataOutFinal) != 0u;
}

std::uint32_t Pdu::declared_data_segment_length() const noexcept {
    if (has_raw_bhs) {
        return load_be24(raw_bhs.data() + 5);
    }
    return static_cast<std::uint32_t>(data.size());
}

std::uint8_t Pdu::declared_ahs_length() const noexcept {
    return has_raw_bhs
               ? raw_bhs[4]
               : static_cast<std::uint8_t>(additional_header.size() / 4u);
}

Pdu Pdu::from_bhs(const std::uint8_t* bhs) {
    Pdu pdu;
    std::copy(bhs, bhs + kBhsSize, pdu.raw_bhs.begin());
    pdu.has_raw_bhs = true;
    pdu.immediate = (bhs[0] & kImmediateOpcodeBit) != 0u;
    pdu.opcode = static_cast<Opcode>(static_cast<std::uint8_t>(bhs[0] & kOpcodeMask));
    pdu.flags = bhs[1];

    switch (pdu.opcode) {
    case Opcode::ScsiCommand:
        pdu.command_reference_number = bhs[3];
        pdu.lun = load_be64(bhs + 8);
        pdu.initiator_task_tag = load_be32(bhs + 16);
        pdu.expected_data_transfer_length = load_be32(bhs + 20);
        pdu.cmd_sn = load_be32(bhs + 24);
        pdu.exp_stat_sn = load_be32(bhs + 28);
        copy_cdb(pdu.cdb, bhs + 32);
        break;
    case Opcode::ScsiResponse:
        pdu.response = bhs[2];
        pdu.status = bhs[3];
        pdu.initiator_task_tag = load_be32(bhs + 16);
        pdu.target_transfer_tag = load_be32(bhs + 20);
        pdu.stat_sn = load_be32(bhs + 24);
        pdu.exp_cmd_sn = load_be32(bhs + 28);
        pdu.max_cmd_sn = load_be32(bhs + 32);
        pdu.exp_data_sn = load_be32(bhs + 36);
        pdu.bidirectional_read_residual_count = load_be32(bhs + 40);
        pdu.residual_count = load_be32(bhs + 44);
        break;
    case Opcode::ScsiDataOut:
        pdu.lun = load_be64(bhs + 8);
        pdu.initiator_task_tag = load_be32(bhs + 16);
        pdu.target_transfer_tag = load_be32(bhs + 20);
        pdu.exp_stat_sn = load_be32(bhs + 24);
        pdu.data_sn = load_be32(bhs + 32);
        pdu.buffer_offset = load_be32(bhs + 36);
        break;
    case Opcode::ScsiDataIn:
        pdu.status = bhs[3];
        pdu.lun = load_be64(bhs + 8);
        pdu.initiator_task_tag = load_be32(bhs + 16);
        pdu.target_transfer_tag = load_be32(bhs + 20);
        pdu.stat_sn = load_be32(bhs + 24);
        pdu.exp_cmd_sn = load_be32(bhs + 28);
        pdu.max_cmd_sn = load_be32(bhs + 32);
        pdu.data_sn = load_be32(bhs + 36);
        pdu.buffer_offset = load_be32(bhs + 40);
        pdu.residual_count = load_be32(bhs + 44);
        break;
    case Opcode::R2t:
        pdu.lun = load_be64(bhs + 8);
        pdu.initiator_task_tag = load_be32(bhs + 16);
        pdu.target_transfer_tag = load_be32(bhs + 20);
        pdu.stat_sn = load_be32(bhs + 24);
        pdu.exp_cmd_sn = load_be32(bhs + 28);
        pdu.max_cmd_sn = load_be32(bhs + 32);
        pdu.r2t_sn = load_be32(bhs + 36);
        pdu.buffer_offset = load_be32(bhs + 40);
        pdu.desired_data_transfer_length = load_be32(bhs + 44);
        break;
    case Opcode::NopOut:
        pdu.lun = load_be64(bhs + 8);
        pdu.initiator_task_tag = load_be32(bhs + 16);
        pdu.target_transfer_tag = load_be32(bhs + 20);
        pdu.exp_stat_sn = load_be32(bhs + 24);
        break;
    case Opcode::NopIn:
        pdu.lun = load_be64(bhs + 8);
        pdu.initiator_task_tag = load_be32(bhs + 16);
        pdu.target_transfer_tag = load_be32(bhs + 20);
        pdu.stat_sn = load_be32(bhs + 24);
        pdu.exp_cmd_sn = load_be32(bhs + 28);
        pdu.max_cmd_sn = load_be32(bhs + 32);
        break;
    case Opcode::Reject:
        pdu.reject_reason = bhs[1];
        pdu.reject_detail = load_be16(bhs + 2);
        pdu.initiator_task_tag = load_be32(bhs + 16);
        pdu.stat_sn = load_be32(bhs + 24);
        pdu.exp_cmd_sn = load_be32(bhs + 28);
        pdu.max_cmd_sn = load_be32(bhs + 32);
        pdu.exp_stat_sn = load_be32(bhs + 36);
        break;
    }

    return pdu;
}

std::array<std::uint8_t, kBhsSize> Pdu::encode_bhs() const {
    validate_encoding(*this);

    std::array<std::uint8_t, kBhsSize> out = has_raw_bhs ? raw_bhs
                                                        : std::array<std::uint8_t, kBhsSize>{};
    out[0] = static_cast<std::uint8_t>(opcode_value(opcode) |
                                       (immediate ? kImmediateOpcodeBit : 0u));
    out[1] = flags;
    out[4] = static_cast<std::uint8_t>(additional_header.size() / 4u);
    store_be24(out.data() + 5, static_cast<std::uint32_t>(data.size()));

    switch (opcode) {
    case Opcode::ScsiCommand:
        out[3] = command_reference_number;
        store_be64(out.data() + 8, lun);
        store_be32(out.data() + 16, initiator_task_tag);
        store_be32(out.data() + 20, expected_data_transfer_length);
        store_be32(out.data() + 24, cmd_sn);
        store_be32(out.data() + 28, exp_stat_sn);
        for (std::size_t index = 0; index < cdb.size(); ++index) {
            out[32u + index] = cdb[index];
        }
        break;
    case Opcode::ScsiResponse:
        out[2] = response;
        out[3] = status;
        store_be32(out.data() + 16, initiator_task_tag);
        store_be32(out.data() + 20, target_transfer_tag);
        store_be32(out.data() + 24, stat_sn);
        store_be32(out.data() + 28, exp_cmd_sn);
        store_be32(out.data() + 32, max_cmd_sn);
        store_be32(out.data() + 36, exp_data_sn);
        store_be32(out.data() + 40, bidirectional_read_residual_count);
        store_be32(out.data() + 44, residual_count);
        break;
    case Opcode::ScsiDataOut:
        store_be64(out.data() + 8, lun);
        store_be32(out.data() + 16, initiator_task_tag);
        store_be32(out.data() + 20, target_transfer_tag);
        store_be32(out.data() + 24, exp_stat_sn);
        store_be32(out.data() + 32, data_sn);
        store_be32(out.data() + 36, buffer_offset);
        break;
    case Opcode::ScsiDataIn:
        out[3] = status;
        store_be64(out.data() + 8, lun);
        store_be32(out.data() + 16, initiator_task_tag);
        store_be32(out.data() + 20, target_transfer_tag);
        store_be32(out.data() + 24, stat_sn);
        store_be32(out.data() + 28, exp_cmd_sn);
        store_be32(out.data() + 32, max_cmd_sn);
        store_be32(out.data() + 36, data_sn);
        store_be32(out.data() + 40, buffer_offset);
        store_be32(out.data() + 44, residual_count);
        break;
    case Opcode::R2t:
        store_be64(out.data() + 8, lun);
        store_be32(out.data() + 16, initiator_task_tag);
        store_be32(out.data() + 20, target_transfer_tag);
        store_be32(out.data() + 24, stat_sn);
        store_be32(out.data() + 28, exp_cmd_sn);
        store_be32(out.data() + 32, max_cmd_sn);
        store_be32(out.data() + 36, r2t_sn);
        store_be32(out.data() + 40, buffer_offset);
        store_be32(out.data() + 44, desired_data_transfer_length);
        break;
    case Opcode::NopOut:
        store_be64(out.data() + 8, lun);
        store_be32(out.data() + 16, initiator_task_tag);
        store_be32(out.data() + 20, target_transfer_tag);
        store_be32(out.data() + 24, exp_stat_sn);
        break;
    case Opcode::NopIn:
        store_be64(out.data() + 8, lun);
        store_be32(out.data() + 16, initiator_task_tag);
        store_be32(out.data() + 20, target_transfer_tag);
        store_be32(out.data() + 24, stat_sn);
        store_be32(out.data() + 28, exp_cmd_sn);
        store_be32(out.data() + 32, max_cmd_sn);
        break;
    case Opcode::Reject:
        out[1] = reject_reason;
        store_be16(out.data() + 2, reject_detail);
        store_be32(out.data() + 16, initiator_task_tag);
        store_be32(out.data() + 24, stat_sn);
        store_be32(out.data() + 28, exp_cmd_sn);
        store_be32(out.data() + 32, max_cmd_sn);
        store_be32(out.data() + 36, exp_stat_sn);
        break;
    }

    return out;
}

Pdu Pdu::scsi_command(std::uint32_t initiator_task_tag,
                      std::uint32_t cmd_sn,
                      std::uint32_t exp_stat_sn,
                      std::uint32_t expected_data_transfer_length,
                      const std::array<std::uint8_t, 16>& cdb,
                      std::uint64_t lun,
                      bool read,
                      bool write,
                      std::uint8_t task_attribute,
                      bool immediate,
                      std::vector<std::uint8_t> immediate_data) {
    Pdu pdu;
    pdu.opcode = Opcode::ScsiCommand;
    pdu.immediate = immediate;
    pdu.flags = static_cast<std::uint8_t>(
        (read ? flags::kRead : 0u) | (write ? flags::kWrite : 0u) |
        (task_attribute & flags::kTaskAttributeMask));
    pdu.lun = lun;
    pdu.initiator_task_tag = initiator_task_tag;
    pdu.expected_data_transfer_length = expected_data_transfer_length;
    pdu.cmd_sn = cmd_sn;
    pdu.exp_stat_sn = exp_stat_sn;
    pdu.cdb = cdb;
    pdu.data = std::move(immediate_data);
    return pdu;
}

Pdu Pdu::scsi_response(std::uint32_t initiator_task_tag,
                       std::uint32_t stat_sn,
                       std::uint32_t exp_cmd_sn,
                       std::uint32_t max_cmd_sn,
                       std::uint8_t status,
                       std::uint8_t response,
                       std::uint32_t residual_count,
                       std::uint32_t exp_data_sn,
                       std::vector<std::uint8_t> sense_data) {
    Pdu pdu;
    pdu.opcode = Opcode::ScsiResponse;
    pdu.response = response;
    pdu.status = status;
    pdu.initiator_task_tag = initiator_task_tag;
    pdu.target_transfer_tag = kInvalidTargetTransferTag;
    pdu.stat_sn = stat_sn;
    pdu.exp_cmd_sn = exp_cmd_sn;
    pdu.max_cmd_sn = max_cmd_sn;
    pdu.exp_data_sn = exp_data_sn;
    pdu.residual_count = residual_count;
    pdu.data = std::move(sense_data);
    return pdu;
}

Pdu Pdu::data_out(std::uint32_t initiator_task_tag,
                  std::uint32_t target_transfer_tag,
                  std::uint32_t exp_stat_sn,
                  std::uint32_t data_sn,
                  std::uint32_t buffer_offset,
                  std::vector<std::uint8_t> data,
                  std::uint64_t lun,
                  bool final) {
    Pdu pdu;
    pdu.opcode = Opcode::ScsiDataOut;
    pdu.flags = final ? flags::kDataOutFinal : 0u;
    pdu.lun = lun;
    pdu.initiator_task_tag = initiator_task_tag;
    pdu.target_transfer_tag = target_transfer_tag;
    pdu.exp_stat_sn = exp_stat_sn;
    pdu.data_sn = data_sn;
    pdu.buffer_offset = buffer_offset;
    pdu.data = std::move(data);
    return pdu;
}

Pdu Pdu::data_in(std::uint32_t initiator_task_tag,
                 std::uint32_t target_transfer_tag,
                 std::uint32_t stat_sn,
                 std::uint32_t exp_cmd_sn,
                 std::uint32_t max_cmd_sn,
                 std::uint32_t data_sn,
                 std::uint32_t buffer_offset,
                 std::vector<std::uint8_t> data,
                 bool final,
                 bool status_present,
                 std::uint8_t status,
                 std::uint32_t residual_count,
                 std::uint64_t lun) {
    Pdu pdu;
    pdu.opcode = Opcode::ScsiDataIn;
    pdu.flags = static_cast<std::uint8_t>(
        (final ? flags::kDataInFinal : 0u) |
        (status_present ? flags::kDataInStatus : 0u));
    pdu.status = status_present ? status : 0u;
    pdu.lun = lun;
    pdu.initiator_task_tag = initiator_task_tag;
    pdu.target_transfer_tag = target_transfer_tag;
    pdu.stat_sn = stat_sn;
    pdu.exp_cmd_sn = exp_cmd_sn;
    pdu.max_cmd_sn = max_cmd_sn;
    pdu.data_sn = data_sn;
    pdu.buffer_offset = buffer_offset;
    pdu.residual_count = residual_count;
    pdu.data = std::move(data);
    return pdu;
}

Pdu Pdu::r2t(std::uint32_t initiator_task_tag,
             std::uint32_t target_transfer_tag,
             std::uint32_t stat_sn,
             std::uint32_t exp_cmd_sn,
             std::uint32_t max_cmd_sn,
             std::uint32_t r2t_sn,
             std::uint32_t buffer_offset,
             std::uint32_t desired_data_transfer_length,
             std::uint64_t lun) {
    Pdu pdu;
    pdu.opcode = Opcode::R2t;
    pdu.lun = lun;
    pdu.initiator_task_tag = initiator_task_tag;
    pdu.target_transfer_tag = target_transfer_tag;
    pdu.stat_sn = stat_sn;
    pdu.exp_cmd_sn = exp_cmd_sn;
    pdu.max_cmd_sn = max_cmd_sn;
    pdu.r2t_sn = r2t_sn;
    pdu.buffer_offset = buffer_offset;
    pdu.desired_data_transfer_length = desired_data_transfer_length;
    return pdu;
}

Pdu Pdu::nop_out(std::uint32_t initiator_task_tag,
                 std::uint32_t target_transfer_tag,
                 std::uint32_t exp_stat_sn,
                 std::vector<std::uint8_t> data,
                 bool immediate) {
    Pdu pdu;
    pdu.opcode = Opcode::NopOut;
    pdu.immediate = immediate;
    pdu.lun = 0;
    pdu.initiator_task_tag = initiator_task_tag;
    pdu.target_transfer_tag = target_transfer_tag;
    pdu.exp_stat_sn = exp_stat_sn;
    pdu.data = std::move(data);
    return pdu;
}

Pdu Pdu::nop_in(std::uint32_t initiator_task_tag,
                std::uint32_t target_transfer_tag,
                std::uint32_t stat_sn,
                std::uint32_t exp_cmd_sn,
                std::uint32_t max_cmd_sn,
                std::vector<std::uint8_t> data) {
    Pdu pdu;
    pdu.opcode = Opcode::NopIn;
    pdu.initiator_task_tag = initiator_task_tag;
    pdu.target_transfer_tag = target_transfer_tag;
    pdu.stat_sn = stat_sn;
    pdu.exp_cmd_sn = exp_cmd_sn;
    pdu.max_cmd_sn = max_cmd_sn;
    pdu.data = std::move(data);
    return pdu;
}

Pdu Pdu::reject(RejectReason reason,
                std::uint32_t initiator_task_tag,
                std::uint32_t stat_sn,
                std::uint32_t exp_cmd_sn,
                std::uint32_t max_cmd_sn,
                std::uint16_t detail,
                std::vector<std::uint8_t> rejected_pdu) {
    Pdu pdu;
    pdu.opcode = Opcode::Reject;
    pdu.reject_reason = static_cast<std::uint8_t>(reason);
    pdu.reject_detail = detail;
    pdu.initiator_task_tag = initiator_task_tag;
    pdu.stat_sn = stat_sn;
    pdu.exp_cmd_sn = exp_cmd_sn;
    pdu.max_cmd_sn = max_cmd_sn;
    pdu.data = std::move(rejected_pdu);
    return pdu;
}

} // namespace iscsi
