#include "xrdc/xrdc.hpp"

#include <cstdint>
#include <iostream>
#include <limits>

namespace {

int failure_count = 0;

void expect(bool condition, const char* expression, const char* test_name) {
    if (!condition) {
        ++failure_count;
        std::cerr << "[FAIL] " << test_name << ": " << expression << '\n';
    }
}

void expect_status(xrdc::StatusCode actual,
                   xrdc::StatusCode expected,
                   const char* expression,
                   const char* test_name) {
    if (actual != expected) {
        ++failure_count;
        std::cerr << "[FAIL] " << test_name << ": " << expression
                  << " expected " << xrdc::status_message(expected)
                  << " but got " << xrdc::status_message(actual) << '\n';
    }
}

#define EXPECT(condition) expect((condition), #condition, test_name)
#define EXPECT_STATUS(actual, expected) \
    expect_status((actual), (expected), #actual, test_name)

xrdc::MasterDomainAssignment make_assignment(
    xrdc::DomainId domain,
    bool privileged = false,
    xrdc::SecurityAttribute security =
        xrdc::SecurityAttribute::ForceNonSecure) {
    xrdc::MasterDomainAssignment assignment;
    assignment.did = domain;
    assignment.privileged = privileged;
    assignment.security = security;
    return assignment;
}

xrdc::MemoryRegion make_region(std::uint64_t start, std::uint64_t end) {
    xrdc::MemoryRegion descriptor;
    descriptor.start = start;
    descriptor.end = end;
    descriptor.valid = true;
    return descriptor;
}

xrdc::PdacSlot make_pdac_slot(bool semaphore_required = true) {
    xrdc::PdacSlot descriptor;
    descriptor.valid = true;
    descriptor.semaphore_required = semaphore_required;
    return descriptor;
}

void test_mda_register_decoding() {
    const char* test_name = "mda_register_decoding";
    const std::uint32_t register_value = 0x53U;
    const xrdc::MasterDomainAssignment decoded =
        xrdc::decode_mda(register_value);

    EXPECT(decoded.did == 3U);
    EXPECT(decoded.privileged);
    EXPECT(decoded.security == xrdc::SecurityAttribute::MasterSecure);
    EXPECT(decoded.secure());
    EXPECT(xrdc::encode_mda(decoded) == register_value);
    EXPECT_STATUS(xrdc::validate_mda(decoded), xrdc::StatusCode::Ok);

    xrdc::MasterDomainAssignment invalid_domain = decoded;
    invalid_domain.did = 16U;
    EXPECT_STATUS(xrdc::validate_mda(invalid_domain),
                  xrdc::StatusCode::DomainOutOfRange);

    xrdc::MasterDomainAssignment invalid_security = decoded;
    invalid_security.security =
        static_cast<xrdc::SecurityAttribute>(7U);
    EXPECT_STATUS(xrdc::validate_mda(invalid_security),
                  xrdc::StatusCode::InvalidSecurityAttribute);
}

void test_region_alignment_validation() {
    const char* test_name = "region_alignment_validation";
    xrdc::XrdcController controller;
    EXPECT_STATUS(controller.configure_master(0U, make_assignment(1U)),
                  xrdc::StatusCode::Ok);

    xrdc::MemoryRegion descriptor = make_region(0x1000U, 0x2000U);
    descriptor.permissions[1U] = xrdc::kAccessRead;
    EXPECT_STATUS(controller.add_region(0U, descriptor), xrdc::StatusCode::Ok);

    xrdc::MemoryRegion unaligned_start = make_region(0x2001U, 0x3000U);
    unaligned_start.permissions[1U] = xrdc::kAccessRead;
    EXPECT_STATUS(controller.add_region(1U, unaligned_start),
                  xrdc::StatusCode::UnalignedRegion);

    xrdc::MemoryRegion unaligned_end = make_region(0x2000U, 0x3001U);
    unaligned_end.permissions[1U] = xrdc::kAccessRead;
    EXPECT_STATUS(controller.add_region(2U, unaligned_end),
                  xrdc::StatusCode::UnalignedRegion);

    xrdc::MemoryRegion empty = make_region(0x3000U, 0x3000U);
    empty.permissions[1U] = xrdc::kAccessRead;
    EXPECT_STATUS(controller.add_region(3U, empty),
                  xrdc::StatusCode::EmptyRegion);

    xrdc::MemoryRegion bad_mask = make_region(0x3000U, 0x4000U);
    bad_mask.permissions[1U] = 0x80U;
    EXPECT_STATUS(controller.add_region(4U, bad_mask),
                  xrdc::StatusCode::InvalidAccessMask);

    EXPECT(controller.region_count() == 1U);
}

void test_overlapping_region_merge() {
    const char* test_name = "overlapping_region_merge";
    xrdc::XrdcController controller;
    EXPECT_STATUS(controller.configure_master(10U, make_assignment(1U)),
                  xrdc::StatusCode::Ok);
    EXPECT_STATUS(controller.configure_master(20U, make_assignment(2U)),
                  xrdc::StatusCode::Ok);

    xrdc::MemoryRegion first = make_region(0x1000U, 0x3000U);
    first.permissions[1U] = xrdc::kAccessRead;
    first.permissions[2U] = xrdc::kAccessRead;
    EXPECT_STATUS(controller.add_region(0U, first), xrdc::StatusCode::Ok);

    xrdc::MemoryRegion second = make_region(0x2000U, 0x4000U);
    second.permissions[1U] = xrdc::kAccessReadWrite;
    second.permissions[2U] = xrdc::kAccessRead;
    EXPECT_STATUS(controller.add_region(1U, second), xrdc::StatusCode::Ok);

    EXPECT(controller.effective_permissions(1U, 0x1800U) ==
           xrdc::kAccessRead);
    EXPECT(controller.effective_permissions(1U, 0x2800U) ==
           xrdc::kAccessReadWrite);
    EXPECT(controller.effective_permissions(1U, 0x3800U) ==
           xrdc::kAccessReadWrite);

    const xrdc::ArbitrationResult read_result =
        controller.arbitrate_memory(10U, 0x1800U, 0x1000U,
                                    xrdc::AccessType::Read);
    EXPECT(read_result.allowed());
    EXPECT(read_result.granted == xrdc::kAccessReadWrite);

    const xrdc::ArbitrationResult write_overlap =
        controller.arbitrate_memory(10U, 0x2000U, 0x1000U,
                                    xrdc::AccessType::Write);
    EXPECT(write_overlap.allowed());

    const xrdc::ArbitrationResult write_gap =
        controller.arbitrate_memory(10U, 0x1800U, 0x1000U,
                                    xrdc::AccessType::Write);
    EXPECT_STATUS(write_gap.status, xrdc::StatusCode::IncompleteMapping);
    EXPECT(!write_gap.allowed());

    const xrdc::ArbitrationResult full_read =
        controller.arbitrate_memory(10U, 0x1000U, 0x3000U,
                                    xrdc::AccessType::Read);
    EXPECT(full_read.allowed());

    const xrdc::ArbitrationResult foreign_write =
        controller.arbitrate_memory(20U, 0x2000U, 0x1000U,
                                    xrdc::AccessType::Write);
    EXPECT_STATUS(foreign_write.status, xrdc::StatusCode::AccessDenied);

    const xrdc::ArbitrationResult foreign_read =
        controller.arbitrate_memory(20U, 0x2000U, 0x1000U,
                                    xrdc::AccessType::Read);
    EXPECT(foreign_read.allowed());
    EXPECT(foreign_read.granted == xrdc::kAccessRead);

    const xrdc::ArbitrationResult execute_result =
        controller.arbitrate_memory(10U, 0x2000U, 0x1000U,
                                    xrdc::AccessType::Execute);
    EXPECT_STATUS(execute_result.status, xrdc::StatusCode::AccessDenied);
}

void test_cross_domain_and_unaligned_spill_blocking() {
    const char* test_name = "cross_domain_and_unaligned_spill_blocking";
    xrdc::XrdcController controller;
    EXPECT_STATUS(controller.configure_master(0U, make_assignment(1U)),
                  xrdc::StatusCode::Ok);
    EXPECT_STATUS(controller.configure_master(1U, make_assignment(2U)),
                  xrdc::StatusCode::Ok);

    xrdc::MemoryRegion protected_region = make_region(0x8000U, 0xA000U);
    protected_region.permissions[1U] = xrdc::kAccessReadWrite;
    EXPECT_STATUS(controller.add_region(0U, protected_region),
                  xrdc::StatusCode::Ok);

    const xrdc::ArbitrationResult owner_read =
        controller.arbitrate_memory(0U, 0x9000U, 0x1000U,
                                    xrdc::AccessType::Read);
    EXPECT(owner_read.allowed());

    const xrdc::ArbitrationResult owner_write =
        controller.arbitrate_memory(0U, 0x9000U, 0x1000U,
                                    xrdc::AccessType::Write);
    EXPECT(owner_write.allowed());

    const xrdc::ArbitrationResult foreign_read =
        controller.arbitrate_memory(1U, 0x9000U, 0x1000U,
                                    xrdc::AccessType::Read);
    EXPECT_STATUS(foreign_read.status, xrdc::StatusCode::AccessDenied);

    const xrdc::ArbitrationResult foreign_write =
        controller.arbitrate_memory(1U, 0x9000U, 0x1000U,
                                    xrdc::AccessType::Write);
    EXPECT_STATUS(foreign_write.status, xrdc::StatusCode::AccessDenied);

    const xrdc::ArbitrationResult spill =
        controller.arbitrate_memory(0U, 0x9FFFU, 2U,
                                    xrdc::AccessType::Read);
    EXPECT_STATUS(spill.status, xrdc::StatusCode::IncompleteMapping);

    const xrdc::ArbitrationResult overflow =
        controller.arbitrate_memory(
            0U, std::numeric_limits<std::uint64_t>::max() - 1U, 4U,
            xrdc::AccessType::Read);
    EXPECT_STATUS(overflow.status, xrdc::StatusCode::RangeOverflow);

    const xrdc::ArbitrationResult zero_size =
        controller.arbitrate_memory(0U, 0x9000U, 0U,
                                    xrdc::AccessType::Read);
    EXPECT_STATUS(zero_size.status, xrdc::StatusCode::InvalidArgument);
}

void test_lk1_semantics() {
    const char* test_name = "lk1_semantics";
    xrdc::XrdcController controller;
    EXPECT_STATUS(controller.raise_lk1(), xrdc::StatusCode::LockNotEnabled);
    EXPECT_STATUS(controller.set_gvld(true), xrdc::StatusCode::Ok);
    EXPECT_STATUS(controller.raise_lk1(), xrdc::StatusCode::Ok);
    EXPECT(controller.lock_state().gvld);
    EXPECT(controller.lock_state().lk1);
    EXPECT(!controller.lock_state().lk2);

    EXPECT_STATUS(controller.configure_master(0U, make_assignment(1U)),
                  xrdc::StatusCode::SecurityConfigurationLocked);
    EXPECT_STATUS(controller.set_gvld(false), xrdc::StatusCode::LockNotEnabled);
    EXPECT_STATUS(controller.clear_lk1(), xrdc::StatusCode::Ok);
    EXPECT_STATUS(controller.configure_master(0U, make_assignment(1U)),
                  xrdc::StatusCode::Ok);

    EXPECT_STATUS(controller.write_lock_register(0x08U),
                  xrdc::StatusCode::InvalidLockRegister);
}

void test_lk2_irreversible_lock() {
    const char* test_name = "lk2_irreversible_lock";
    xrdc::XrdcController controller;
    EXPECT_STATUS(controller.configure_master(0U, make_assignment(1U)),
                  xrdc::StatusCode::Ok);

    xrdc::MemoryRegion descriptor = make_region(0x1000U, 0x3000U);
    descriptor.permissions[1U] = xrdc::kAccessReadWrite;
    EXPECT_STATUS(controller.add_region(0U, descriptor), xrdc::StatusCode::Ok);

    EXPECT_STATUS(controller.write_lock_register(0x07U), xrdc::StatusCode::Ok);
    const xrdc::LockStateBits locked_state = controller.lock_state();
    EXPECT(locked_state.gvld);
    EXPECT(locked_state.lk1);
    EXPECT(locked_state.lk2);

    EXPECT_STATUS(controller.write_mda_register(0U, 0x02U),
                  xrdc::StatusCode::IrreversibleLock);
    const std::optional<xrdc::MasterDomainAssignment> assignment =
        controller.master_assignment(0U);
    EXPECT(assignment.has_value());
    EXPECT(assignment->did == 1U);

    xrdc::MemoryRegion widened = descriptor;
    widened.start = 0U;
    EXPECT_STATUS(controller.update_region(0U, widened),
                  xrdc::StatusCode::IrreversibleLock);
    const std::optional<xrdc::MemoryRegion> stored_region =
        controller.region(0U);
    EXPECT(stored_region.has_value());
    EXPECT(stored_region->start == 0x1000U);

    EXPECT_STATUS(controller.write_lock_register(0x00U),
                  xrdc::StatusCode::IrreversibleLock);
    EXPECT_STATUS(controller.write_lock_register(0x01U),
                  xrdc::StatusCode::IrreversibleLock);
    EXPECT_STATUS(controller.clear_lk1(), xrdc::StatusCode::IrreversibleLock);
    EXPECT_STATUS(controller.add_region(1U, make_region(0x4000U, 0x5000U)),
                  xrdc::StatusCode::IrreversibleLock);

    const xrdc::LockStateBits after_attempts = controller.lock_state();
    EXPECT(after_attempts == locked_state);

    const xrdc::ArbitrationResult read_result =
        controller.arbitrate_memory(0U, 0x1000U, 0x1000U,
                                    xrdc::AccessType::Read);
    EXPECT(read_result.allowed());
}

void test_lk2_requires_gvld() {
    const char* test_name = "lk2_requires_gvld";
    xrdc::XrdcController controller;
    EXPECT_STATUS(controller.raise_lk2(), xrdc::StatusCode::LockNotEnabled);
    EXPECT_STATUS(controller.set_gvld(true), xrdc::StatusCode::Ok);
    EXPECT_STATUS(controller.raise_lk2(), xrdc::StatusCode::Ok);
    EXPECT_STATUS(controller.set_gvld(false), xrdc::StatusCode::IrreversibleLock);
}

void test_pdac_semaphore_gate() {
    const char* test_name = "pdac_semaphore_gate";
    xrdc::XrdcController controller;
    EXPECT_STATUS(controller.configure_master(1U, make_assignment(1U)),
                  xrdc::StatusCode::Ok);
    EXPECT_STATUS(controller.configure_master(2U, make_assignment(2U)),
                  xrdc::StatusCode::Ok);

    xrdc::PdacSlot slot = make_pdac_slot();
    slot.permissions[1U] = xrdc::kAccessReadWrite;
    slot.permissions[2U] = xrdc::kAccessReadWrite;
    EXPECT_STATUS(controller.add_peripheral(7U, slot), xrdc::StatusCode::Ok);

    EXPECT_STATUS(controller.arbitrate_peripheral(
                      1U, 7U, xrdc::AccessType::Read).status,
                  xrdc::StatusCode::SemaphoreNotOwned);

    EXPECT(controller.acquire_peripheral(1U, 7U).allowed());
    EXPECT(controller.semaphore_owner(7U) ==
           std::optional<xrdc::DomainId>(1U));
    EXPECT(controller.arbitrate_peripheral(
               1U, 7U, xrdc::AccessType::Read).allowed());
    EXPECT(controller.arbitrate_peripheral(
               1U, 7U, xrdc::AccessType::Write).allowed());

    EXPECT_STATUS(controller.acquire_peripheral(2U, 7U).status,
                  xrdc::StatusCode::SemaphoreBusy);
    EXPECT_STATUS(controller.arbitrate_peripheral(
                      2U, 7U, xrdc::AccessType::Read).status,
                  xrdc::StatusCode::SemaphoreBusy);
    EXPECT_STATUS(controller.release_peripheral(2U, 7U).status,
                  xrdc::StatusCode::SemaphoreNotOwned);
    EXPECT(controller.semaphore_owner(7U) ==
           std::optional<xrdc::DomainId>(1U));

    EXPECT(controller.release_peripheral(1U, 7U).allowed());
    EXPECT(!controller.semaphore_owner(7U).has_value());
    EXPECT(controller.acquire_peripheral(2U, 7U).allowed());
    EXPECT(controller.semaphore_owner(7U) ==
           std::optional<xrdc::DomainId>(2U));
}

void test_pdac_access_and_disabled_gate() {
    const char* test_name = "pdac_access_and_disabled_gate";
    xrdc::XrdcController controller;
    EXPECT_STATUS(controller.configure_master(1U, make_assignment(1U)),
                  xrdc::StatusCode::Ok);
    EXPECT_STATUS(controller.configure_master(2U, make_assignment(2U)),
                  xrdc::StatusCode::Ok);

    xrdc::PdacSlot protected_slot = make_pdac_slot();
    protected_slot.permissions[1U] = xrdc::kAccessRead;
    EXPECT_STATUS(controller.add_peripheral(9U, protected_slot),
                  xrdc::StatusCode::Ok);
    EXPECT_STATUS(controller.acquire_peripheral(2U, 9U).status,
                  xrdc::StatusCode::PeripheralAccessDenied);
    EXPECT_STATUS(controller.arbitrate_peripheral(
                      2U, 9U, xrdc::AccessType::Read).status,
                  xrdc::StatusCode::PeripheralAccessDenied);

    xrdc::PdacSlot open_slot = make_pdac_slot(false);
    open_slot.permissions[2U] = xrdc::kAccessRead;
    EXPECT_STATUS(controller.add_peripheral(10U, open_slot),
                  xrdc::StatusCode::Ok);
    EXPECT(controller.arbitrate_peripheral(
               2U, 10U, xrdc::AccessType::Read).allowed());
    EXPECT_STATUS(controller.acquire_peripheral(2U, 10U).status,
                  xrdc::StatusCode::SemaphoreDisabled);
}

} // namespace

int main() {
    test_mda_register_decoding();
    test_region_alignment_validation();
    test_overlapping_region_merge();
    test_cross_domain_and_unaligned_spill_blocking();
    test_lk1_semantics();
    test_lk2_irreversible_lock();
    test_lk2_requires_gvld();
    test_pdac_semaphore_gate();
    test_pdac_access_and_disabled_gate();

    if (failure_count != 0) {
        std::cerr << failure_count << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all xrdc tests passed\n";
    return 0;
}
