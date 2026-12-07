#include "srmmu/srmmu.hpp"

#include <cstdio>
#include <map>
#include <vector>

using namespace srmmu;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

#define SRMMU_CHECK(condition)                                                             \
    do {                                                                                   \
        ++g_check_count;                                                                   \
        if (!(condition)) {                                                                \
            ++g_failure_count;                                                             \
            std::printf("CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #condition);       \
        }                                                                                  \
    } while (0)

#define SRMMU_CHECK_EQ(actual, expected)                                                  \
    do {                                                                                   \
        const auto actual_value = (actual);                                                \
        const auto expected_value = (expected);                                             \
        ++g_check_count;                                                                   \
        if (!(actual_value == expected_value)) {                                           \
            ++g_failure_count;                                                             \
            std::printf("CHECK_EQ failed %s:%d: %s == %s\n", __FILE__, __LINE__,         \
                        #actual, #expected);                                              \
        }                                                                                  \
    } while (0)

class TestTableImage {
public:
    explicit TestTableImage(std::size_t memory_size = 0x100000)
        : memory_(memory_size, 0) {
        context_table_ = allocate(1024, 1024);
    }

    std::uint32_t allocate(std::uint32_t alignment, std::uint32_t bytes) {
        bump_ = (bump_ + alignment - 1U) & ~(alignment - 1U);
        const std::uint32_t address = bump_;
        bump_ += bytes;
        return address;
    }

    void write32(std::uint32_t address, std::uint32_t value) {
        writeBe32(memory_.data() + address, value);
    }

    std::uint32_t context_table() const { return context_table_; }
    const std::vector<std::uint8_t>& memory() const { return memory_; }

    std::uint32_t level1_table(std::uint8_t context) {
        const auto found = level1_tables_.find(context);
        if (found != level1_tables_.end()) {
            return found->second;
        }
        const std::uint32_t table = allocate(1024, 1024);
        write32(context_table_ + static_cast<std::uint32_t>(context) * 4U,
                encodePtdWord(table));
        level1_tables_[context] = table;
        return table;
    }

    std::uint32_t level2_table(std::uint32_t level1, std::uint32_t index1) {
        const std::pair<std::uint32_t, std::uint32_t> key{level1, index1};
        const auto found = level2_tables_.find(key);
        if (found != level2_tables_.end()) {
            return found->second;
        }
        const std::uint32_t table = allocate(256, 256);
        write32(level1 + index1 * 4U, encodePtdWord(table));
        level2_tables_[key] = table;
        return table;
    }

    std::uint32_t level3_table(std::uint32_t level2, std::uint32_t index2) {
        const std::pair<std::uint32_t, std::uint32_t> key{level2, index2};
        const auto found = level3_tables_.find(key);
        if (found != level3_tables_.end()) {
            return found->second;
        }
        const std::uint32_t table = allocate(256, 256);
        write32(level2 + index2 * 4U, encodePtdWord(table));
        level3_tables_[key] = table;
        return table;
    }

    void map_4k(std::uint8_t context, std::uint32_t virtual_address,
                std::uint32_t physical_base, std::uint8_t acc) {
        const std::uint32_t index1 = (virtual_address >> 24) & 0xFFU;
        const std::uint32_t index2 = (virtual_address >> 18) & 0x3FU;
        const std::uint32_t index3 = (virtual_address >> 12) & 0x3FU;
        const std::uint32_t level1 = level1_table(context);
        const std::uint32_t level2 = level2_table(level1, index1);
        const std::uint32_t level3 = level3_table(level2, index2);
        write32(level3 + index3 * 4U, encodePteWord(physical_base, acc));
    }

    void map_256k(std::uint8_t context, std::uint32_t virtual_address,
                  std::uint32_t physical_base, std::uint8_t acc) {
        const std::uint32_t index1 = (virtual_address >> 24) & 0xFFU;
        const std::uint32_t index2 = (virtual_address >> 18) & 0x3FU;
        const std::uint32_t level1 = level1_table(context);
        const std::uint32_t level2 = level2_table(level1, index1);
        write32(level2 + index2 * 4U, encodePteWord(physical_base, acc));
    }

    void map_16m(std::uint8_t context, std::uint32_t virtual_address,
                 std::uint32_t physical_base, std::uint8_t acc) {
        const std::uint32_t index1 = (virtual_address >> 24) & 0xFFU;
        const std::uint32_t level1 = level1_table(context);
        write32(level1 + index1 * 4U, encodePteWord(physical_base, acc));
    }

    RegisterSnapshot snapshot(std::uint8_t context = 0,
                              std::uint32_t sfsr = 0) const {
        RegisterSnapshot result;
        result.cr = kCrEnable;
        result.ctpr = encodeShiftedPointer(context_table_);
        result.ctx = context;
        result.sfsr = sfsr;
        return result;
    }

    MemoryImage image() const { return MemoryImage(memory_); }

    std::map<std::uint8_t, std::uint32_t>& level1_map() {
        return level1_tables_;
    }
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t>&
    level2_map() {
        return level2_tables_;
    }
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t>&
    level3_map() {
        return level3_tables_;
    }

private:
    std::vector<std::uint8_t> memory_;
    std::uint32_t bump_ = 0x10000;
    std::uint32_t context_table_ = 0;
    std::map<std::uint8_t, std::uint32_t> level1_tables_;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t>
        level2_tables_;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t>
        level3_tables_;
};

MemoryRequest make_request(std::uint32_t address, std::uint32_t length,
                          std::uint8_t asi,
                          AccessOperation operation = AccessOperation::Read,
                          bool supervisor = false) {
    return MemoryRequest{address, length, asi, operation, supervisor};
}

void test_big_endian_snapshot_and_codec() {
    std::uint8_t block[20] = {};
    writeBe32(block + 0, kCrEnable | kCrNoFault | kCrBootMode);
    writeBe32(block + 4, encodeShiftedPointer(0x00100000U));
    writeBe32(block + 8, 0x07U);
    writeBe32(block + 12, 0x000A000AU);
    writeBe32(block + 16, 0x12345678U);

    SRMMU_CHECK_EQ(readBe16((const std::uint8_t*)"\x12\x34"), 0x1234U);
    SRMMU_CHECK_EQ(readBe32((const std::uint8_t*)"\x12\x34\x56\x78"),
                  0x12345678U);

    const RegisterSnapshot snapshot =
        RegisterSnapshot::fromBigEndianWords(block, sizeof(block));
    SRMMU_CHECK(snapshot.mmuEnabled());
    SRMMU_CHECK(snapshot.noFaultMode());
    SRMMU_CHECK(snapshot.bootMode());
    SRMMU_CHECK_EQ(snapshot.contextTablePhysicalBase(), 0x00100000U);
    SRMMU_CHECK_EQ(snapshot.contextNumber(), 7U);
    SRMMU_CHECK_EQ(snapshot.sfsr, 0x000A000AU);
    SRMMU_CHECK_EQ(snapshot.sfar, 0x12345678U);

    std::uint8_t encoded[4] = {};
    writeBe32(encoded, 0xCAFEBABE);
    SRMMU_CHECK_EQ(readBe32(encoded), 0xCAFEBABEU);
}

void test_acc_eight_state_matrix() {
    static constexpr bool expected[8][6] = {
        {true, true, false, false, false, false},
        {true, true, false, false, true, true},
        {true, true, true, true, false, false},
        {true, true, true, true, true, true},
        {false, false, true, true, false, false},
        {true, true, false, false, false, true},
        {false, true, false, true, false, false},
        {false, true, false, true, false, true},
    };

    for (std::uint8_t acc = 0; acc < 8; ++acc) {
        for (unsigned category = 0; category < 6; ++category) {
            SRMMU_CHECK_EQ(
                permissionAllowed(acc, static_cast<AccessCategory>(category)),
                expected[acc][category]);
        }
    }

    const struct AsiCase {
        std::uint8_t asi;
        AccessOperation operation;
        AccessCategory category;
    } cases[] = {
        {kAsiUserInstruction, AccessOperation::Execute,
         AccessCategory::UserExecute},
        {kAsiSupervisorInstruction, AccessOperation::Execute,
         AccessCategory::SupervisorExecute},
        {kAsiUserData, AccessOperation::Read, AccessCategory::UserRead},
        {kAsiUserData, AccessOperation::Write, AccessCategory::UserWrite},
        {kAsiSupervisorData, AccessOperation::Read,
         AccessCategory::SupervisorRead},
        {kAsiSupervisorData, AccessOperation::Write,
         AccessCategory::SupervisorWrite},
    };

    for (std::uint8_t acc = 0; acc < 8; ++acc) {
        for (const AsiCase& test_case : cases) {
            const PermissionDecision decision = evaluatePermission(
                acc, test_case.asi, test_case.operation, false);
            SRMMU_CHECK(decision.category == test_case.category);
            SRMMU_CHECK_EQ(decision.allowed,
                           expected[acc][static_cast<unsigned>(
                               test_case.category)]);
        }
    }

    SRMMU_CHECK(!evaluatePermission(4, kAsiUserData, AccessOperation::Read,
                                    false)
                    .allowed);
    SRMMU_CHECK(!evaluatePermission(4, kAsiUserData, AccessOperation::Write,
                                    false)
                    .allowed);
    SRMMU_CHECK(evaluatePermission(4, kAsiUserInstruction,
                                  AccessOperation::Execute, false)
                    .allowed);
    for (std::uint8_t acc = 6; acc <= 7; ++acc) {
        SRMMU_CHECK(!evaluatePermission(acc, kAsiUserData,
                                       AccessOperation::Read, false)
                        .allowed);
        SRMMU_CHECK(!evaluatePermission(acc, kAsiUserData,
                                       AccessOperation::Write, false)
                        .allowed);
        SRMMU_CHECK(!evaluatePermission(acc, kAsiUserInstruction,
                                       AccessOperation::Execute, false)
                        .allowed);
        SRMMU_CHECK(evaluatePermission(acc, kAsiSupervisorData,
                                      AccessOperation::Read, false)
                        .allowed);
        SRMMU_CHECK(evaluatePermission(acc, kAsiSupervisorInstruction,
                                      AccessOperation::Execute, false)
                        .allowed);
    }
    SRMMU_CHECK(!evaluatePermission(6, kAsiSupervisorData,
                                    AccessOperation::Write, false)
                    .allowed);
    SRMMU_CHECK(evaluatePermission(7, kAsiSupervisorData,
                                  AccessOperation::Write, false)
                    .allowed);
}

void test_entry_types_and_alignment() {
    SRMMU_CHECK(entryType(0x00000000U) == EntryType::Invalid);
    SRMMU_CHECK(entryType(0x00000001U) == EntryType::PageTableDescriptor);
    SRMMU_CHECK(entryType(0x00000002U) == EntryType::PageTableEntry);
    SRMMU_CHECK(entryType(0x00000003U) == EntryType::Reserved);

    SRMMU_CHECK(isNaturallyAligned(0x00100000U, kPageSize256KiB));
    SRMMU_CHECK(!isNaturallyAligned(0x00101000U, kPageSize256KiB));
    SRMMU_CHECK(isNaturallyAligned(0x01000000U, kPageSize16MiB));
    SRMMU_CHECK(!isNaturallyAligned(0x01001000U, kPageSize16MiB));

    TestTableImage system;
    system.map_4k(0, 0x00000000U, 0x00050000U, 3);
    const MemoryImage image = system.image();
    SrmmuEngine engine(image, system.snapshot());

    AccessOutcome outcome =
        engine.access(make_request(0x00000000U, 1, kAsiUserData));
    SRMMU_CHECK(outcome.allowed);
    SRMMU_CHECK_EQ(outcome.segments.size(), 1U);
    SRMMU_CHECK_EQ(outcome.segments[0].physicalAddress, 0x00050000U);
    SRMMU_CHECK_EQ(outcome.segments[0].mapping.pageSize, kPageSize4KiB);
    SRMMU_CHECK(outcome.segments[0].mapping.terminalLevel ==
                WalkLevel::Level3);

    system.map_16m(0, 0x40000000U, 0x01000000U, 7);
    const MemoryImage large_image = system.image();
    SrmmuEngine large_engine(large_image, system.snapshot());
    AccessOutcome large_ok = large_engine.access(
        make_request(0x40000000U, 1, kAsiSupervisorData,
                     AccessOperation::Read, true));
    SRMMU_CHECK(large_ok.allowed);
    SRMMU_CHECK_EQ(large_ok.segments.size(), 1U);
    SRMMU_CHECK_EQ(large_ok.segments[0].physicalAddress, 0x01000000U);
    SRMMU_CHECK_EQ(large_ok.segments[0].mapping.pageSize, kPageSize16MiB);
    SRMMU_CHECK(large_ok.segments[0].mapping.terminalLevel ==
                WalkLevel::Level1);

    const std::uint32_t level1 = system.level1_map().at(0);
    const std::uint32_t l1_index = (0x40000000U >> 24) & 0xFFU;
    system.write32(level1 + l1_index * 4U,
                   encodePteWord(0x01001000U, 7));
    const MemoryImage bad_l1_image = system.image();
    SrmmuEngine bad_l1_engine(bad_l1_image, system.snapshot());
    AccessOutcome bad_l1 = bad_l1_engine.access(
        make_request(0x40000000U, 1, kAsiSupervisorData,
                     AccessOperation::Read, true));
    SRMMU_CHECK(!bad_l1.allowed);
    SRMMU_CHECK(bad_l1.fault.type == FaultType::Translation);
    SRMMU_CHECK(bad_l1.fault.level == WalkLevel::Level1);
    SRMMU_CHECK_EQ((bad_l1_engine.registers().sfsr >>
                    kSfsrFaultTypeShift) & 0x7U,
                   static_cast<std::uint32_t>(FaultType::Translation));
    SRMMU_CHECK_EQ((bad_l1_engine.registers().sfsr >> kSfsrLevelShift) & 0x3U,
                   1U);
    SRMMU_CHECK_EQ(bad_l1_engine.registers().sfar, 0x40000000U);
    SRMMU_CHECK((bad_l1_engine.registers().sfsr & kSfsrOverwrite) == 0);

    TestTableImage l2_system;
    l2_system.map_256k(0, 0x00040000U, 0x00200000U, 3);
    const MemoryImage l2_image = l2_system.image();
    SrmmuEngine l2_engine(l2_image, l2_system.snapshot());
    AccessOutcome l2_ok = l2_engine.access(
        make_request(0x00040000U, 1, kAsiUserData));
    SRMMU_CHECK(l2_ok.allowed);
    SRMMU_CHECK_EQ(l2_ok.segments[0].physicalAddress, 0x00200000U);
    SRMMU_CHECK_EQ(l2_ok.segments[0].mapping.pageSize, kPageSize256KiB);

    const std::uint32_t l2_level1 = l2_system.level1_map().at(0);
    const std::uint32_t l2_table =
        l2_system.level2_map().at({l2_level1, 0U});
    l2_system.write32(l2_table + 1U * 4U,
                      encodePteWord(0x00201000U, 3));
    const MemoryImage bad_l2_image = l2_system.image();
    SrmmuEngine bad_l2_engine(bad_l2_image, l2_system.snapshot());
    AccessOutcome bad_l2 = bad_l2_engine.access(
        make_request(0x00040000U, 1, kAsiUserData));
    SRMMU_CHECK(!bad_l2.allowed);
    SRMMU_CHECK(bad_l2.fault.type == FaultType::Translation);
    SRMMU_CHECK(bad_l2.fault.level == WalkLevel::Level2);
    SRMMU_CHECK_EQ((bad_l2_engine.registers().sfsr >> kSfsrLevelShift) & 0x3U,
                   2U);
    SRMMU_CHECK_EQ(bad_l2_engine.registers().sfar, 0x00040000U);

    TestTableImage et_system;
    et_system.map_4k(0, 0x00000000U, 0x00050000U, 3);
    const std::uint32_t et_l1 = et_system.level1_map().at(0);
    const std::uint32_t et_l2 = et_system.level2_map().at({et_l1, 0U});
    const std::uint32_t et_l3 = et_system.level3_map().at({et_l2, 0U});

    et_system.write32(et_l3, 0x00000003U);
    const MemoryImage reserved_image = et_system.image();
    SrmmuEngine reserved_engine(reserved_image, et_system.snapshot());
    AccessOutcome reserved = reserved_engine.access(
        make_request(0x00000000U, 1, kAsiUserData));
    SRMMU_CHECK(!reserved.allowed);
    SRMMU_CHECK(reserved.fault.type == FaultType::Translation);
    SRMMU_CHECK(reserved.fault.level == WalkLevel::Level3);

    et_system.write32(et_l3, 0x00000000U);
    const MemoryImage invalid_image = et_system.image();
    SrmmuEngine invalid_engine(invalid_image, et_system.snapshot());
    AccessOutcome invalid = invalid_engine.access(
        make_request(0x00000000U, 1, kAsiUserData));
    SRMMU_CHECK(!invalid.allowed);
    SRMMU_CHECK(invalid.fault.type == FaultType::InvalidEntry);
    SRMMU_CHECK(invalid.fault.level == WalkLevel::Level3);
}

void test_acc_engine_fault_encoding() {
    TestTableImage system;
    system.map_4k(0, 0x00001000U, 0x00050000U, 4);
    const MemoryImage system_image = system.image();
    SrmmuEngine engine(system_image, system.snapshot());

    AccessOutcome user_read = engine.access(
        make_request(0x00001000U, 1, kAsiUserData, AccessOperation::Read));
    SRMMU_CHECK(!user_read.allowed);
    SRMMU_CHECK(user_read.fault.type == FaultType::AccessProtection);
    SRMMU_CHECK_EQ(engine.registers().sfsr, 0x000A000AU);
    SRMMU_CHECK_EQ(engine.registers().sfar, 0x00001000U);

    AccessOutcome user_write = engine.access(
        make_request(0x00001000U, 1, kAsiUserData, AccessOperation::Write));
    SRMMU_CHECK(!user_write.allowed);
    SRMMU_CHECK(user_write.fault.type == FaultType::AccessProtection);
    SRMMU_CHECK_EQ((engine.registers().sfsr >> kSfsrAccessTypeShift) & 0x7U,
                   static_cast<std::uint32_t>(AccessCategory::UserWrite));

    SrmmuEngine execute_engine(system_image, system.snapshot());
    AccessOutcome execute = execute_engine.access(
        make_request(0x00001000U, 1, kAsiUserInstruction,
                     AccessOperation::Execute));
    SRMMU_CHECK(execute.allowed);
    SRMMU_CHECK_EQ(execute.segments[0].physicalAddress, 0x00050000U);

    TestTableImage privileged_system;
    privileged_system.map_4k(0, 0x00002000U, 0x00051000U, 6);
    const MemoryImage privileged_image = privileged_system.image();
    SrmmuEngine privilege_engine(privileged_image,
                                 privileged_system.snapshot());
    AccessOutcome user_to_supervisor_page = privilege_engine.access(
        make_request(0x00002000U, 1, kAsiUserData, AccessOperation::Read));
    SRMMU_CHECK(!user_to_supervisor_page.allowed);
    SRMMU_CHECK(user_to_supervisor_page.fault.type ==
                FaultType::PrivilegeViolation);
    SRMMU_CHECK_EQ(privilege_engine.registers().sfsr, 0x000A000EU);

    AccessOutcome supervisor_write_denied = privilege_engine.access(
        make_request(0x00002000U, 1, kAsiSupervisorData,
                     AccessOperation::Write, true));
    SRMMU_CHECK(!supervisor_write_denied.allowed);
    SRMMU_CHECK(supervisor_write_denied.fault.type ==
                FaultType::AccessProtection);
    SRMMU_CHECK_EQ(privilege_engine.registers().sfsr & kSfsrOverwrite,
                  kSfsrOverwrite);
    SRMMU_CHECK_EQ((privilege_engine.registers().sfsr >>
                    kSfsrAccessTypeShift) & 0x7U,
                   static_cast<std::uint32_t>(
                       AccessCategory::SupervisorWrite));

    SrmmuEngine supervisor_read_engine(privileged_image,
                                        privileged_system.snapshot());
    AccessOutcome supervisor_read = supervisor_read_engine.access(
        make_request(0x00002000U, 1, kAsiSupervisorData,
                     AccessOperation::Read, true));
    SRMMU_CHECK(supervisor_read.allowed);

    SrmmuEngine supervisor_execute_engine(privileged_image,
                                           privileged_system.snapshot());
    AccessOutcome supervisor_execute = supervisor_execute_engine.access(
        make_request(0x00002000U, 1, kAsiSupervisorInstruction,
                     AccessOperation::Execute, true));
    SRMMU_CHECK(supervisor_execute.allowed);
}

void test_bypass_asi_and_mmu_register_guard() {
    MemoryImage empty_memory;
    RegisterSnapshot registers;
    registers.cr = kCrEnable;
    SrmmuEngine user_bypass_engine(empty_memory, registers);

    AccessOutcome user_bypass = user_bypass_engine.access(
        make_request(0x12345678U, 4, kAsiLeonBypass,
                     AccessOperation::Read, false));
    SRMMU_CHECK(!user_bypass.allowed);
    SRMMU_CHECK(user_bypass.fault.type == FaultType::PrivilegeViolation);
    SRMMU_CHECK_EQ((user_bypass_engine.registers().sfsr >>
                    kSfsrAsiShift) & 0xFFU,
                   kAsiLeonBypass);
    SRMMU_CHECK_EQ((user_bypass_engine.registers().sfsr >>
                    kSfsrFaultTypeShift) & 0x7U,
                   static_cast<std::uint32_t>(
                       FaultType::PrivilegeViolation));
    SRMMU_CHECK_EQ(user_bypass_engine.registers().sfar, 0x12345678U);

    SrmmuEngine supervisor_bypass_engine(empty_memory, registers);
    AccessOutcome supervisor_bypass = supervisor_bypass_engine.access(
        make_request(0x12345678U, 4, kAsiLeonBypass,
                     AccessOperation::Read, true));
    SRMMU_CHECK(supervisor_bypass.allowed);
    SRMMU_CHECK_EQ(supervisor_bypass.segments.size(), 1U);
    SRMMU_CHECK_EQ(supervisor_bypass.segments[0].physicalAddress,
                   0x12345678U);
    SRMMU_CHECK_EQ(supervisor_bypass_engine.registers().sfsr, 0U);

    SrmmuEngine register_engine(empty_memory, registers);
    RegisterWriteResult user_cr_write = register_engine.writeMmuRegister(
        0x00, kCrEnable | kCrNoFault | kCrBootMode, false);
    SRMMU_CHECK(!user_cr_write.accepted);
    SRMMU_CHECK_EQ(register_engine.registers().cr, kCrEnable);
    SRMMU_CHECK(user_cr_write.fault.type == FaultType::PrivilegeViolation);
    SRMMU_CHECK_EQ((register_engine.registers().sfsr >> kSfsrAsiShift) &
                       0xFFU,
                   kAsiSrmmuRegisters);
    SRMMU_CHECK_EQ(register_engine.registers().sfar, 0x00U);

    RegisterWriteResult supervisor_cr_write = register_engine.writeMmuRegister(
        0x00, kCrEnable | kCrNoFault, true);
    SRMMU_CHECK(supervisor_cr_write.accepted);
    SRMMU_CHECK_EQ(register_engine.registers().cr,
                   kCrEnable | kCrNoFault);

    RegisterWriteResult user_ctpr_write = register_engine.writeMmuRegister(
        0x04, 0xDEAD0000U, false);
    SRMMU_CHECK(!user_ctpr_write.accepted);
    SRMMU_CHECK_EQ(register_engine.registers().ctpr, 0U);
}

void test_burst_segmentation_mixed_boundaries_and_wrap() {
    TestTableImage four_k_system;
    four_k_system.map_4k(0, 0x00000000U, 0x00060000U, 3);
    four_k_system.map_4k(0, 0x00001000U, 0x00061000U, 3);
    const MemoryImage four_k_image = four_k_system.image();
    SrmmuEngine four_k_engine(four_k_image, four_k_system.snapshot());
    AccessOutcome crossing_4k = four_k_engine.access(
        make_request(0x00000FFCU, 16, kAsiUserData));
    SRMMU_CHECK(crossing_4k.allowed);
    SRMMU_CHECK_EQ(crossing_4k.segments.size(), 2U);
    SRMMU_CHECK_EQ(crossing_4k.segments[0].virtualAddress, 0x00000FFCU);
    SRMMU_CHECK_EQ(crossing_4k.segments[0].length, 4U);
    SRMMU_CHECK_EQ(crossing_4k.segments[0].physicalAddress, 0x00060FFCU);
    SRMMU_CHECK_EQ(crossing_4k.segments[1].virtualAddress, 0x00001000U);
    SRMMU_CHECK_EQ(crossing_4k.segments[1].length, 12U);
    SRMMU_CHECK_EQ(crossing_4k.segments[1].physicalAddress, 0x00061000U);

    TestTableImage crossing_256k_system;
    crossing_256k_system.map_4k(0, 0x0003F000U, 0x00080000U, 3);
    crossing_256k_system.map_256k(0, 0x00040000U, 0x00700000U, 3);
    const MemoryImage crossing_256k_image = crossing_256k_system.image();
    SrmmuEngine crossing_256k_engine(crossing_256k_image,
                                      crossing_256k_system.snapshot());
    AccessOutcome crossing_256k = crossing_256k_engine.access(
        make_request(0x0003FFFCU, 16, kAsiUserData));
    SRMMU_CHECK(crossing_256k.allowed);
    SRMMU_CHECK_EQ(crossing_256k.segments.size(), 2U);
    SRMMU_CHECK_EQ(crossing_256k.segments[0].length, 4U);
    SRMMU_CHECK_EQ(crossing_256k.segments[0].physicalAddress, 0x00080FFCU);
    SRMMU_CHECK_EQ(crossing_256k.segments[1].length, 12U);
    SRMMU_CHECK_EQ(crossing_256k.segments[1].physicalAddress, 0x00700000U);
    SRMMU_CHECK_EQ(crossing_256k.segments[1].mapping.pageSize,
                   kPageSize256KiB);

    TestTableImage crossing_16m_system;
    crossing_16m_system.map_4k(0, 0x00FFF000U, 0x00090000U, 3);
    crossing_16m_system.map_16m(0, 0x01000000U, 0x03000000U, 3);
    const MemoryImage crossing_16m_image = crossing_16m_system.image();
    SrmmuEngine crossing_16m_engine(crossing_16m_image,
                                     crossing_16m_system.snapshot());
    AccessOutcome crossing_16m = crossing_16m_engine.access(
        make_request(0x00FFFFFCU, 16, kAsiUserData));
    SRMMU_CHECK(crossing_16m.allowed);
    SRMMU_CHECK_EQ(crossing_16m.segments.size(), 2U);
    SRMMU_CHECK_EQ(crossing_16m.segments[0].length, 4U);
    SRMMU_CHECK_EQ(crossing_16m.segments[0].physicalAddress, 0x00090FFCU);
    SRMMU_CHECK_EQ(crossing_16m.segments[1].length, 12U);
    SRMMU_CHECK_EQ(crossing_16m.segments[1].physicalAddress, 0x03000000U);
    SRMMU_CHECK_EQ(crossing_16m.segments[1].mapping.pageSize,
                   kPageSize16MiB);

    TestTableImage wrap_system;
    wrap_system.map_4k(0, 0xFFFFF000U, 0x000A0000U, 3);
    wrap_system.map_4k(0, 0x00000000U, 0x000B0000U, 3);
    const MemoryImage wrap_image = wrap_system.image();
    SrmmuEngine wrap_engine(wrap_image, wrap_system.snapshot());
    AccessOutcome wrapped = wrap_engine.access(
        make_request(0xFFFFFFFCU, 16, kAsiUserData));
    SRMMU_CHECK(wrapped.allowed);
    SRMMU_CHECK_EQ(wrapped.segments.size(), 2U);
    SRMMU_CHECK_EQ(wrapped.segments[0].virtualAddress, 0xFFFFFFFCU);
    SRMMU_CHECK_EQ(wrapped.segments[0].length, 4U);
    SRMMU_CHECK_EQ(wrapped.segments[0].physicalAddress, 0x000A0FFCU);
    SRMMU_CHECK_EQ(wrapped.segments[1].virtualAddress, 0x00000000U);
    SRMMU_CHECK_EQ(wrapped.segments[1].length, 12U);
    SRMMU_CHECK_EQ(wrapped.segments[1].physicalAddress, 0x000B0000U);

    TestTableImage mixed_permission_system;
    mixed_permission_system.map_4k(0, 0x00000000U, 0x00060000U, 3);
    mixed_permission_system.map_4k(0, 0x00001000U, 0x00061000U, 4);
    const MemoryImage mixed_image = mixed_permission_system.image();
    SrmmuEngine mixed_engine(mixed_image, mixed_permission_system.snapshot());
    AccessOutcome mixed_denied = mixed_engine.access(
        make_request(0x00000FFCU, 16, kAsiUserData));
    SRMMU_CHECK(!mixed_denied.allowed);
    SRMMU_CHECK_EQ(mixed_denied.segments.size(), 1U);
    SRMMU_CHECK_EQ(mixed_denied.fault.virtualAddress, 0x00001000U);
    SRMMU_CHECK(mixed_denied.fault.type == FaultType::AccessProtection);
}

void test_sfsr_overwrite_semantics() {
    TestTableImage system;
    system.map_4k(0, 0x00000000U, 0x00050000U, 4);
    const MemoryImage system_image = system.image();
    SrmmuEngine engine(system_image, system.snapshot());

    AccessOutcome first = engine.access(
        make_request(0x00000000U, 1, kAsiUserData));
    SRMMU_CHECK(!first.allowed);
    SRMMU_CHECK_EQ(engine.registers().sfsr, 0x000A000AU);
    SRMMU_CHECK((engine.registers().sfsr & kSfsrOverwrite) == 0);

    AccessOutcome second = engine.access(
        make_request(0x00000000U, 1, kAsiUserData));
    SRMMU_CHECK(!second.allowed);
    SRMMU_CHECK((engine.registers().sfsr & kSfsrOverwrite) != 0);
    SRMMU_CHECK((engine.registers().sfsr & kSfsrFaultValid) != 0);
    SRMMU_CHECK_EQ(engine.registers().sfsr, 0x000A000BU);
    SRMMU_CHECK_EQ(engine.registers().sfar, 0x00000000U);

    engine.clearFaultStatus();
    AccessOutcome after_clear = engine.access(
        make_request(0x00000000U, 1, kAsiUserData));
    SRMMU_CHECK(!after_clear.allowed);
    SRMMU_CHECK_EQ(engine.registers().sfsr, 0x000A000AU);
}

void test_cross_context_exclusive_alias_audit() {
    TestTableImage system;
    system.map_4k(0, 0x00100000U, 0x00050000U, 1);
    system.map_4k(1, 0x00200000U, 0x00050000U, 1);

    AuditOptions exclusive_options;
    exclusive_options.contexts = {0, 1};
    exclusive_options.exclusivePhysicalPages = {0x00050000U};
    const AuditReport report = auditCrossContextAliases(
        system.image(), system.snapshot(0), exclusive_options);

    SRMMU_CHECK_EQ(report.mappings.size(), 2U);
    SRMMU_CHECK_EQ(report.aliases.size(), 1U);
    SRMMU_CHECK(report.hasCrossContextAlias());
    SRMMU_CHECK(report.hasExclusiveCrossContextAlias());
    SRMMU_CHECK_EQ(report.aliases[0].owners.size(), 2U);
    SRMMU_CHECK_EQ(report.aliases[0].physicalStart, 0x00050000U);
    const std::vector<std::uint8_t> alias_contexts = {
        report.aliases[0].owners[0].context,
        report.aliases[0].owners[1].context};
    SRMMU_CHECK((alias_contexts == std::vector<std::uint8_t>{0, 1}) ||
                (alias_contexts == std::vector<std::uint8_t>{1, 0}));

    AuditOptions shared_options;
    shared_options.contexts = {0, 1};
    const AuditReport shared_report = auditCrossContextAliases(
        system.image(), system.snapshot(0), shared_options);
    SRMMU_CHECK_EQ(shared_report.aliases.size(), 1U);
    SRMMU_CHECK(!shared_report.hasExclusiveCrossContextAlias());

    TestTableImage distinct_system;
    distinct_system.map_4k(0, 0x00100000U, 0x00050000U, 1);
    distinct_system.map_4k(1, 0x00200000U, 0x00051000U, 1);
    AuditOptions distinct_options;
    distinct_options.contexts = {0, 1};
    const AuditReport distinct_report = auditCrossContextAliases(
        distinct_system.image(), distinct_system.snapshot(0),
        distinct_options);
    SRMMU_CHECK(distinct_report.aliases.empty());
    SRMMU_CHECK(!distinct_report.hasExclusiveCrossContextAlias());
}

void test_mmu_disabled_identity_path() {
    TestTableImage system;
    system.map_4k(0, 0x00001000U, 0x00050000U, 0);
    RegisterSnapshot disabled = system.snapshot();
    disabled.cr = 0;
    const MemoryImage disabled_image = system.image();
    SrmmuEngine engine(disabled_image, disabled);
    AccessOutcome outcome = engine.access(
        make_request(0x00001234U, 2, kAsiUserData));
    SRMMU_CHECK(outcome.allowed);
    SRMMU_CHECK(outcome.mmuDisabled);
    SRMMU_CHECK_EQ(outcome.segments.size(), 1U);
    SRMMU_CHECK_EQ(outcome.segments[0].physicalAddress, 0x00001234U);
    SRMMU_CHECK_EQ(engine.registers().sfsr, 0U);
}

}  // namespace

int main() {
    test_big_endian_snapshot_and_codec();
    test_acc_eight_state_matrix();
    test_entry_types_and_alignment();
    test_acc_engine_fault_encoding();
    test_bypass_asi_and_mmu_register_guard();
    test_burst_segmentation_mixed_boundaries_and_wrap();
    test_sfsr_overwrite_semantics();
    test_cross_context_exclusive_alias_audit();
    test_mmu_disabled_identity_path();

    std::printf("srmmu unit tests: %d checks, %d failures\n",
                g_check_count, g_failure_count);
    return g_failure_count == 0 ? 0 : 1;
}
