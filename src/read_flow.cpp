#include "iscsi/read_flow.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace iscsi {

ReadFlow::ReadFlow(ReadFlowConfig config,
                   std::uint32_t initiator_task_tag,
                   std::uint32_t target_transfer_tag,
                   std::uint32_t stat_sn,
                   std::uint32_t exp_cmd_sn,
                   std::uint32_t max_cmd_sn,
                   std::uint64_t lun)
    : config_(config),
      initiator_task_tag_(initiator_task_tag),
      target_transfer_tag_(target_transfer_tag),
      next_stat_sn_(stat_sn),
      exp_cmd_sn_(exp_cmd_sn),
      max_cmd_sn_(max_cmd_sn),
      lun_(lun) {
}

ReadResult ReadFlow::build(const std::vector<std::uint8_t>& data,
                           bool merge_status,
                           std::uint8_t status,
                           std::uint32_t residual_count) {
    ReadResult result;
    if (config_.max_recv_data_segment_length == 0u) {
        result.error = "MaxRecvDataSegmentLength must be non-zero";
        return result;
    }
    if (data.size() > std::numeric_limits<std::uint32_t>::max()) {
        result.error = "read payload exceeds the 32-bit iSCSI offset space";
        return result;
    }

    const std::size_t chunk_size =
        static_cast<std::size_t>(config_.max_recv_data_segment_length);
    std::size_t offset = 0;
    bool emitted = false;

    while (offset < data.size()) {
        const std::size_t length = std::min(chunk_size, data.size() - offset);
        const bool final = offset + length == data.size();
        const bool status_present = merge_status && final;

        std::vector<std::uint8_t> chunk(
            data.begin() + static_cast<std::vector<std::uint8_t>::difference_type>(offset),
            data.begin() +
                static_cast<std::vector<std::uint8_t>::difference_type>(offset + length));

        result.pdus.push_back(Pdu::data_in(
            initiator_task_tag_, target_transfer_tag_, next_stat_sn_, exp_cmd_sn_,
            max_cmd_sn_, next_data_sn_,
            static_cast<std::uint32_t>(offset), std::move(chunk), final,
            status_present, status, residual_count, lun_));
        ++next_stat_sn_;
        ++next_data_sn_;
        ++result.data_in_count;
        emitted = true;
        offset += length;
    }

    if (merge_status && !emitted) {
        result.pdus.push_back(Pdu::data_in(
            initiator_task_tag_, target_transfer_tag_, next_stat_sn_, exp_cmd_sn_,
            max_cmd_sn_, next_data_sn_, 0u, {}, true, true, status,
            residual_count, lun_));
        ++next_stat_sn_;
        ++next_data_sn_;
        ++result.data_in_count;
    }

    result.status_merged = merge_status;
    if (!merge_status) {
        result.pdus.push_back(Pdu::scsi_response(
            initiator_task_tag_, next_stat_sn_, exp_cmd_sn_, max_cmd_sn_, status,
            0u, residual_count, result.data_in_count));
        ++next_stat_sn_;
    }

    return result;
}

} // namespace iscsi
