#include "tests.hpp"
#include "test_harness.hpp"

#include "iscsi/cmd_sn_window.hpp"

#include <array>
#include <cstdint>
#include <vector>

using namespace iscsi;

namespace test {
namespace {

Pdu command(std::uint32_t cmd_sn, bool immediate = false) {
    std::array<std::uint8_t, 16> cdb{};
    return Pdu::scsi_command(0x1000u + cmd_sn, cmd_sn, 0u, 0u, cdb, 0u, true,
                             false, 0u, immediate);
}

std::vector<std::uint32_t> cmd_sns(const std::vector<Pdu>& pdus) {
    std::vector<std::uint32_t> values;
    values.reserve(pdus.size());
    for (const Pdu& pdu : pdus) {
        values.push_back(pdu.cmd_sn);
    }
    return values;
}

void test_serial_arithmetic() {
    CHECK(serial_number_compare(0xffffffffu, 0u) < 0);
    CHECK(serial_number_compare(0u, 0xffffffffu) > 0);
    CHECK(serial_number_compare(7u, 7u) == 0);
    CHECK(serial_number_in_range(0u, 0xfffffffeu, 4u));
    CHECK(serial_number_in_range(0xffffffffu, 0xfffffffeu, 4u));
    CHECK(!serial_number_in_range(5u, 0xfffffffeu, 4u));
}

void test_wrap_reordering() {
    CmdSnWindow window(0xfffffffeu, 4u, 0u);

    CmdSnResult result = window.receive(command(0u));
    CHECK(result.disposition == CmdSnDisposition::Queued);
    CHECK_EQ(window.queued(), static_cast<std::size_t>(1));

    result = window.receive(command(0xffffffffu));
    CHECK(result.disposition == CmdSnDisposition::Queued);

    result = window.receive(command(0xfffffffeu));
    CHECK(result.disposition == CmdSnDisposition::Delivered);
    CHECK_EQ(result.delivered.size(), static_cast<std::size_t>(3));
    CHECK_EQ(cmd_sns(result.delivered)[0], 0xfffffffeu);
    CHECK_EQ(cmd_sns(result.delivered)[1], 0xffffffffu);
    CHECK_EQ(cmd_sns(result.delivered)[2], 0u);
    CHECK_EQ(window.exp_cmd_sn(), 1u);
    CHECK_EQ(window.queued(), static_cast<std::size_t>(0));

    result = window.receive(command(2u));
    CHECK(result.disposition == CmdSnDisposition::Queued);
    result = window.receive(command(1u));
    CHECK(result.disposition == CmdSnDisposition::Delivered);
    CHECK_EQ(result.delivered.size(), static_cast<std::size_t>(2));
    CHECK_EQ(cmd_sns(result.delivered)[0], 1u);
    CHECK_EQ(cmd_sns(result.delivered)[1], 2u);
    CHECK_EQ(window.exp_cmd_sn(), 3u);

    result = window.receive(command(0u));
    CHECK(result.disposition == CmdSnDisposition::Duplicate);
    CHECK(result.delivered.empty());

    result = window.receive(command(5u));
    CHECK(result.disposition == CmdSnDisposition::OutOfWindow);
    CHECK(result.delivered.empty());
}

void test_immediate_bypass() {
    CmdSnWindow window(10u, 20u, 0u);
    CmdSnResult result = window.receive(command(15u, true));
    CHECK(result.disposition == CmdSnDisposition::ImmediateDelivered);
    CHECK_EQ(result.delivered.size(), static_cast<std::size_t>(1));
    CHECK_EQ(window.exp_cmd_sn(), 10u);
    CHECK_EQ(window.max_cmd_sn(), 20u);

    result = window.receive(command(12u, true));
    CHECK(result.disposition == CmdSnDisposition::ImmediateDelivered);
    CHECK_EQ(window.exp_cmd_sn(), 10u);
}

void test_sliding_window_across_wrap() {
    CmdSnWindow window(0xfffffffeu, 0u, 3u);
    CHECK_EQ(window.max_cmd_sn(), 0u);

    CmdSnResult result = window.receive(command(0xfffffffeu));
    CHECK(result.disposition == CmdSnDisposition::Delivered);
    CHECK_EQ(window.exp_cmd_sn(), 0xffffffffu);
    CHECK_EQ(window.max_cmd_sn(), 1u);

    result = window.receive(command(0u));
    CHECK(result.disposition == CmdSnDisposition::Queued);
    CHECK_EQ(window.exp_cmd_sn(), 0xffffffffu);
    CHECK_EQ(window.max_cmd_sn(), 1u);

    result = window.receive(command(0xffffffffu));
    CHECK(result.disposition == CmdSnDisposition::Delivered);
    CHECK_EQ(result.delivered.size(), static_cast<std::size_t>(2));
    CHECK_EQ(cmd_sns(result.delivered)[0], 0xffffffffu);
    CHECK_EQ(cmd_sns(result.delivered)[1], 0u);
    CHECK_EQ(window.exp_cmd_sn(), 1u);
    CHECK_EQ(window.max_cmd_sn(), 3u);

    result = window.receive(command(1u));
    CHECK(result.disposition == CmdSnDisposition::Delivered);
    CHECK_EQ(window.exp_cmd_sn(), 2u);
    CHECK_EQ(window.max_cmd_sn(), 4u);
}

} // namespace

void run_cmd_sn_tests() {
    test_serial_arithmetic();
    test_wrap_reordering();
    test_immediate_bypass();
    test_sliding_window_across_wrap();
}

} // namespace test
