#pragma once

#include "iscsi/pdu.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace iscsi {

struct ReadFlowConfig {
    std::uint32_t max_recv_data_segment_length = 8192u;
};

struct ReadResult {
    std::vector<Pdu> pdus;
    bool status_merged = false;
    std::uint32_t data_in_count = 0;
    std::string error;

    bool ok() const noexcept {
        return error.empty();
    }
};

class ReadFlow {
public:
    ReadFlow(ReadFlowConfig config,
             std::uint32_t initiator_task_tag,
             std::uint32_t target_transfer_tag,
             std::uint32_t stat_sn,
             std::uint32_t exp_cmd_sn,
             std::uint32_t max_cmd_sn,
             std::uint64_t lun = 0);

    ReadResult build(const std::vector<std::uint8_t>& data,
                     bool merge_status,
                     std::uint8_t status = 0,
                     std::uint32_t residual_count = 0);

    std::uint32_t next_stat_sn() const noexcept {
        return next_stat_sn_;
    }

    std::uint32_t next_data_sn() const noexcept {
        return next_data_sn_;
    }

private:
    ReadFlowConfig config_;
    std::uint32_t initiator_task_tag_;
    std::uint32_t target_transfer_tag_;
    std::uint32_t next_stat_sn_;
    std::uint32_t exp_cmd_sn_;
    std::uint32_t max_cmd_sn_;
    std::uint64_t lun_;
    std::uint32_t next_data_sn_ = 0u;
};

} // namespace iscsi
