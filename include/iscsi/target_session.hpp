#pragma once

#include "iscsi/cmd_sn_window.hpp"
#include "iscsi/codec.hpp"
#include "iscsi/read_flow.hpp"
#include "iscsi/write_flow.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace iscsi {

struct TargetSessionConfig {
    DigestConfig digest{};
    std::uint32_t max_recv_data_segment_length = 8192u;
    std::uint32_t first_burst_length = 65536u;
    std::uint32_t max_burst_length = 262144u;
    std::uint32_t max_outstanding_r2t = 1u;
    bool immediate_data = true;
    bool initial_r2t = false;
    std::uint32_t command_window = 64u;
    std::uint32_t initial_exp_cmd_sn = 1u;
    std::uint32_t initial_stat_sn = 1u;
};

struct CompletedWrite {
    std::uint32_t initiator_task_tag = 0;
    std::uint32_t target_transfer_tag = 0;
    std::vector<std::uint8_t> data;
};

struct TargetResult {
    std::vector<Pdu> outgoing;
    std::vector<Pdu> delivered_commands;
    std::vector<Pdu> dropped_commands;
    std::vector<CompletedWrite> completed_writes;
    std::string error;
    bool connection_fatal = false;

    bool ok() const noexcept {
        return error.empty();
    }
};

class TargetSession {
public:
    explicit TargetSession(TargetSessionConfig config = TargetSessionConfig{});

    TargetResult receive_bytes(const std::uint8_t* data, std::size_t size);
    TargetResult receive_bytes(const std::vector<std::uint8_t>& data);
    TargetResult receive_pdu(const Pdu& pdu);

    std::uint32_t exp_cmd_sn() const noexcept {
        return command_window_.exp_cmd_sn();
    }

    std::uint32_t max_cmd_sn() const noexcept {
        return command_window_.max_cmd_sn();
    }

    std::uint32_t stat_sn() const noexcept {
        return next_stat_sn_;
    }

    std::size_t queued_commands() const noexcept {
        return command_window_.queued();
    }

    const TargetSessionConfig& config() const noexcept {
        return config_;
    }

private:
    void process_pdu(const Pdu& pdu, TargetResult& result);
    void process_delivered_command(const Pdu& pdu, TargetResult& result);
    void process_data_out(const Pdu& pdu, TargetResult& result);
    void add_r2t_pdus(const Pdu& command,
                      const WriteFlow& flow,
                      const WriteUpdate& update,
                      TargetResult& result);
    void add_reject(RejectReason reason,
                    const Pdu& source,
                    TargetResult& result,
                    std::uint16_t detail = 0);
    std::uint32_t allocate_target_transfer_tag() noexcept;

    TargetSessionConfig config_;
    PduParser parser_;
    CmdSnWindow command_window_;
    std::uint32_t next_stat_sn_;
    std::uint32_t next_target_transfer_tag_ = 1u;
    std::unordered_map<std::uint32_t, std::unique_ptr<WriteFlow>> writes_;
};

} // namespace iscsi
