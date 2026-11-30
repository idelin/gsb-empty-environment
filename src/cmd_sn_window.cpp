#include "iscsi/cmd_sn_window.hpp"

#include <iterator>
#include <utility>

namespace iscsi {

int serial_number_compare(std::uint32_t lhs, std::uint32_t rhs) noexcept {
    if (lhs == rhs) {
        return 0;
    }
    const std::uint32_t distance = lhs - rhs;
    return (distance & 0x80000000u) != 0u ? -1 : 1;
}

CmdSnWindow::CmdSnWindow(std::uint32_t exp_cmd_sn,
                         std::uint32_t max_cmd_sn,
                         std::uint32_t sliding_window)
    : exp_cmd_sn_(exp_cmd_sn),
      max_cmd_sn_(max_cmd_sn),
      sliding_window_(sliding_window) {
    if (sliding_window_ != 0u) {
        max_cmd_sn_ = exp_cmd_sn_ + sliding_window_ - 1u;
    }
}

void CmdSnWindow::set_bounds(std::uint32_t exp_cmd_sn,
                             std::uint32_t max_cmd_sn) {
    exp_cmd_sn_ = exp_cmd_sn;
    max_cmd_sn_ = max_cmd_sn;
    if (sliding_window_ != 0u) {
        max_cmd_sn_ = exp_cmd_sn_ + sliding_window_ - 1u;
    }
}

void CmdSnWindow::set_sliding_window(std::uint32_t command_count) {
    sliding_window_ = command_count;
    if (sliding_window_ != 0u) {
        max_cmd_sn_ = exp_cmd_sn_ + sliding_window_ - 1u;
    }
}

std::vector<Pdu> CmdSnWindow::deliver_contiguous() {
    std::vector<Pdu> delivered;
    while (true) {
        const auto entry = pending_.find(exp_cmd_sn_);
        if (entry == pending_.end()) {
            break;
        }
        delivered.push_back(std::move(entry->second));
        pending_.erase(entry);
        ++exp_cmd_sn_;
        if (sliding_window_ != 0u) {
            max_cmd_sn_ = exp_cmd_sn_ + sliding_window_ - 1u;
        }
    }
    return delivered;
}

CmdSnResult CmdSnWindow::receive(Pdu command) {
    CmdSnResult result;

    if (command.immediate) {
        result.disposition = CmdSnDisposition::ImmediateDelivered;
        result.delivered.push_back(std::move(command));
        return result;
    }

    if (serial_number_compare(command.cmd_sn, exp_cmd_sn_) < 0) {
        result.disposition = CmdSnDisposition::Duplicate;
        return result;
    }

    if (serial_number_compare(command.cmd_sn, max_cmd_sn_) > 0) {
        result.disposition = CmdSnDisposition::OutOfWindow;
        return result;
    }

    if (pending_.find(command.cmd_sn) != pending_.end()) {
        result.disposition = CmdSnDisposition::Duplicate;
        return result;
    }

    if (command.cmd_sn == exp_cmd_sn_) {
        result.delivered.push_back(std::move(command));
        ++exp_cmd_sn_;
        if (sliding_window_ != 0u) {
            max_cmd_sn_ = exp_cmd_sn_ + sliding_window_ - 1u;
        }
        std::vector<Pdu> following = deliver_contiguous();
        result.delivered.insert(result.delivered.end(),
                                std::make_move_iterator(following.begin()),
                                std::make_move_iterator(following.end()));
        result.disposition = CmdSnDisposition::Delivered;
        return result;
    }

    pending_.emplace(command.cmd_sn, std::move(command));
    result.disposition = CmdSnDisposition::Queued;
    return result;
}

} // namespace iscsi
