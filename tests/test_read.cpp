#include "tests.hpp"
#include "test_harness.hpp"

#include "iscsi/read_flow.hpp"

#include <cstdint>
#include <vector>

using namespace iscsi;

namespace test {
namespace {

std::vector<std::uint8_t> read_pattern(std::size_t length) {
    std::vector<std::uint8_t> data(length);
    for (std::size_t index = 0; index < length; ++index) {
        data[index] = static_cast<std::uint8_t>(index & 0xffu);
    }
    return data;
}

void test_split_and_merged_status() {
    ReadFlowConfig config;
    config.max_recv_data_segment_length = 300u;
    ReadFlow flow(config, 0x11223344u, 0xffffffffu, 10u, 20u, 40u);
    const std::vector<std::uint8_t> data = read_pattern(1000u);

    ReadResult result = flow.build(data, true, 0x02u, 0u);
    CHECK(result.ok());
    CHECK(result.status_merged);
    CHECK_EQ(result.data_in_count, 4u);
    CHECK_EQ(result.pdus.size(), static_cast<std::size_t>(4));
    CHECK_EQ(result.pdus[0].data.size(), static_cast<std::size_t>(300));
    CHECK_EQ(result.pdus[1].data.size(), static_cast<std::size_t>(300));
    CHECK_EQ(result.pdus[2].data.size(), static_cast<std::size_t>(300));
    CHECK_EQ(result.pdus[3].data.size(), static_cast<std::size_t>(100));
    CHECK_EQ(result.pdus[0].buffer_offset, 0u);
    CHECK_EQ(result.pdus[1].buffer_offset, 300u);
    CHECK_EQ(result.pdus[2].buffer_offset, 600u);
    CHECK_EQ(result.pdus[3].buffer_offset, 900u);

    std::vector<std::uint8_t> reassembled;
    for (std::size_t index = 0; index < result.pdus.size(); ++index) {
        const Pdu& pdu = result.pdus[index];
        CHECK(pdu.opcode == Opcode::ScsiDataIn);
        CHECK_EQ(pdu.data_sn, static_cast<std::uint32_t>(index));
        CHECK_EQ(pdu.stat_sn, 10u + static_cast<std::uint32_t>(index));
        CHECK_EQ(pdu.data_in_final(), index + 1u == result.pdus.size());
        CHECK_EQ(pdu.data_in_status_present(), index + 1u == result.pdus.size());
        if (index + 1u == result.pdus.size()) {
            CHECK_EQ(pdu.status, 0x02u);
        } else {
            CHECK_EQ(pdu.status, 0x00u);
        }
        reassembled.insert(reassembled.end(), pdu.data.begin(), pdu.data.end());
    }
    CHECK(reassembled == data);
    CHECK_EQ(flow.next_data_sn(), 4u);
    CHECK_EQ(flow.next_stat_sn(), 14u);
}

void test_separate_response() {
    ReadFlowConfig config;
    config.max_recv_data_segment_length = 400u;
    ReadFlow flow(config, 0x11223344u, 0xffffffffu, 7u, 30u, 50u);
    const std::vector<std::uint8_t> data = read_pattern(900u);

    ReadResult result = flow.build(data, false, 0x00u, 0u);
    CHECK(result.ok());
    CHECK(!result.status_merged);
    CHECK_EQ(result.data_in_count, 3u);
    CHECK_EQ(result.pdus.size(), static_cast<std::size_t>(4));
    CHECK(result.pdus[3].opcode == Opcode::ScsiResponse);
    CHECK_EQ(result.pdus[3].status, 0x00u);
    CHECK_EQ(result.pdus[3].exp_data_sn, 3u);
    CHECK_EQ(result.pdus[3].stat_sn, 10u);
    for (std::size_t index = 0; index < 3u; ++index) {
        CHECK(!result.pdus[index].data_in_status_present());
    }
}

void test_empty_read_with_merged_status() {
    ReadFlow flow(ReadFlowConfig{128u}, 1u, 2u, 9u, 1u, 8u);
    ReadResult result = flow.build({}, true, 0x00u, 0u);
    CHECK(result.ok());
    CHECK_EQ(result.pdus.size(), static_cast<std::size_t>(1));
    CHECK(result.pdus[0].opcode == Opcode::ScsiDataIn);
    CHECK(result.pdus[0].data.empty());
    CHECK(result.pdus[0].data_in_final());
    CHECK(result.pdus[0].data_in_status_present());
    CHECK_EQ(result.pdus[0].data_sn, 0u);
    CHECK_EQ(result.pdus[0].stat_sn, 9u);
}

} // namespace

void run_read_tests() {
    test_split_and_merged_status();
    test_separate_response();
    test_empty_read_with_merged_status();
}

} // namespace test
