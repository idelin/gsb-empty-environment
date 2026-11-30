#pragma once

#include "iscsi/pdu.hpp"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace iscsi {

// RFC 1982 serial-number comparison for a 32-bit sequence space.  Values
// exactly half the space apart are ambiguous by the RFC; this implementation
// deterministically treats them as "less than".
int serial_number_compare(std::uint32_t lhs, std::uint32_t rhs) noexcept;

inline bool serial_number_less(std::uint32_t lhs, std::uint32_t rhs) noexcept {
    return serial_number_compare(lhs, rhs) < 0;
}

inline bool serial_number_in_range(std::uint32_t value,
                                   std::uint32_t first,
                                   std::uint32_t last) noexcept {
    return serial_number_compare(value, first) >= 0 &&
           serial_number_compare(last, value) >= 0;
}

enum class CmdSnDisposition {
    Delivered,
    Queued,
    ImmediateDelivered,
    Duplicate,
    OutOfWindow
};

struct CmdSnResult {
    CmdSnDisposition disposition = CmdSnDisposition::Queued;
    std::vector<Pdu> delivered;
};

class CmdSnWindow {
public:
    // A non-zero sliding_window automatically advances MaxCmdSN to
    // ExpCmdSN + sliding_window - 1 after every in-order delivery.
    explicit CmdSnWindow(std::uint32_t exp_cmd_sn = 1u,
                         std::uint32_t max_cmd_sn = 0xffffffffu,
                         std::uint32_t sliding_window = 0u);

    CmdSnResult receive(Pdu command);

    void set_bounds(std::uint32_t exp_cmd_sn, std::uint32_t max_cmd_sn);
    void set_sliding_window(std::uint32_t command_count);

    std::uint32_t exp_cmd_sn() const noexcept {
        return exp_cmd_sn_;
    }

    std::uint32_t max_cmd_sn() const noexcept {
        return max_cmd_sn_;
    }

    std::uint32_t sliding_window() const noexcept {
        return sliding_window_;
    }

    std::size_t queued() const noexcept {
        return pending_.size();
    }

private:
    std::vector<Pdu> deliver_contiguous();

    std::uint32_t exp_cmd_sn_;
    std::uint32_t max_cmd_sn_;
    std::uint32_t sliding_window_;
    std::unordered_map<std::uint32_t, Pdu> pending_;
};

} // namespace iscsi
