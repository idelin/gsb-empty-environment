#include "tdx/validation.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            std::cerr << __FILE__ << ":" << __LINE__                         \
                      << ": CHECK failed: " #condition << '\n';              \
            ++g_failures;                                                    \
        }                                                                    \
    } while (false)

constexpr tdx::TdId kTdA = 0x1000000U;
constexpr tdx::TdId kTdB = 0x2000000U;
constexpr tdx::Gpa kGpa2M = 0x40000000U;
constexpr tdx::Frame kHpa2M = 0x10000000U;

tdx::Seamcall make_add(tdx::TdId td, tdx::Gpa gpa, tdx::Frame hpa,
                       tdx::SeptPermissions permissions = {}) {
    tdx::Seamcall call;
    call.op = tdx::SeamcallOp::PAGE_ADD;
    call.td = td;
    call.gpa = gpa;
    call.hpa = hpa;
    call.page_size = tdx::SeptPageSize::SIZE_4K;
    call.permissions = permissions;
    return call;
}

tdx::Seamcall make_sized(tdx::SeamcallOp op, tdx::TdId td, tdx::Gpa gpa,
                         tdx::Frame hpa, tdx::SeptPageSize size) {
    tdx::Seamcall call;
    call.op = op;
    call.td = td;
    call.gpa = gpa;
    call.hpa = hpa;
    call.page_size = size;
    return call;
}

tdx::Seamcall make_track(tdx::TdId td, tdx::Epoch epoch = 0U) {
    tdx::Seamcall call;
    call.op = tdx::SeamcallOp::MEM_TRACK;
    call.td = td;
    call.epoch = epoch;
    return call;
}

bool add_range_2m(tdx::TdxValidator& validator, tdx::TdId td, tdx::Gpa gpa,
                  tdx::Frame hpa, tdx::SeptPermissions permissions) {
    for (std::size_t index = 0U; index < tdx::kEntriesPerTable; ++index) {
        const std::uint64_t offset =
            static_cast<std::uint64_t>(index) * tdx::kSize4K;
        const tdx::StepResult result = validator.apply(
            make_add(td, gpa + offset, hpa + offset, permissions));
        if (!result.ok()) {
            return false;
        }
    }
    return true;
}

bool has_code(const tdx::StepResult& result, tdx::ViolationCode code) {
    for (const tdx::Violation& violation : result.violations) {
        if (violation.code == code) {
            return true;
        }
    }
    return false;
}

bool has_code(const tdx::ValidationReport& report, tdx::ViolationCode code) {
    for (const tdx::Violation& violation : report.violations) {
        if (violation.code == code) {
            return true;
        }
    }
    return false;
}

void test_add_promote_demote_remove() {
    tdx::TdxValidator validator;
    validator.register_vcpu(1U, kTdA, 1U);
    const tdx::SeptPermissions permissions{true, false, true, false};

    CHECK(add_range_2m(validator, kTdA, kGpa2M, kHpa2M, permissions));

    tdx::Seamcall promote = make_sized(
        tdx::SeamcallOp::PROMOTE, kTdA, kGpa2M, kHpa2M,
        tdx::SeptPageSize::SIZE_2M);
    promote.permissions = permissions;
    promote.enforce_permissions = true;
    CHECK(validator.apply(promote).ok());

    const tdx::SeptEntry* large = validator.sept().find(kTdA, kGpa2M);
    CHECK(large != nullptr);
    if (large != nullptr) {
        CHECK(large->page_size == tdx::SeptPageSize::SIZE_2M);
        CHECK(large->state == tdx::SeptState::MAPPED);
        CHECK(large->hpa == kHpa2M);
        CHECK(large->permissions == permissions);
    }
    CHECK(validator.sept().find(kTdA, kGpa2M + tdx::kSize4K) == nullptr);
    const tdx::PamtPage* promoted = validator.pamt().find(
        tdx::PamtLevel::LEVEL_2M, kHpa2M);
    CHECK(promoted != nullptr);
    if (promoted != nullptr) {
        CHECK(promoted->type == tdx::PageType::PT_REG);
        CHECK(promoted->owner == kTdA);
    }

    tdx::Seamcall demote = make_sized(
        tdx::SeamcallOp::DEMOTE, kTdA, kGpa2M, kHpa2M,
        tdx::SeptPageSize::SIZE_2M);
    CHECK(validator.apply(demote).ok());
    CHECK(validator.sept().find(kTdA, kGpa2M) != nullptr);
    if (validator.sept().find(kTdA, kGpa2M) != nullptr) {
        CHECK(validator.sept().find(kTdA, kGpa2M)->page_size ==
              tdx::SeptPageSize::SIZE_4K);
    }

    bool inherited = true;
    for (std::size_t index = 0U; index < tdx::kEntriesPerTable; ++index) {
        const std::uint64_t offset =
            static_cast<std::uint64_t>(index) * tdx::kSize4K;
        const tdx::SeptEntry* child =
            validator.sept().find(kTdA, kGpa2M + offset);
        if (child == nullptr) {
            inherited = false;
            continue;
        }
        if (child->state != tdx::SeptState::MAPPED ||
            child->page_size != tdx::SeptPageSize::SIZE_4K ||
            child->hpa != kHpa2M + offset ||
            child->permissions != permissions) {
            inherited = false;
        }
    }
    CHECK(inherited);

    promote.epoch = 0U;
    CHECK(validator.apply(promote).ok());
    tdx::Seamcall block = make_sized(
        tdx::SeamcallOp::BLOCK, kTdA, kGpa2M, kHpa2M,
        tdx::SeptPageSize::SIZE_2M);
    CHECK(validator.apply(block).ok());
    CHECK(validator.apply(make_track(kTdA)).ok());
    CHECK(validator.td_epoch(kTdA) == 2U);
    CHECK(validator.update_vcpu_epoch(1U, 2U));

    tdx::Seamcall remove = make_sized(
        tdx::SeamcallOp::REMOVE, kTdA, kGpa2M, kHpa2M,
        tdx::SeptPageSize::SIZE_2M);
    remove.epoch = 2U;
    CHECK(validator.apply(remove).ok());

    const tdx::SeptEntry* removed = validator.sept().find(kTdA, kGpa2M);
    CHECK(removed != nullptr);
    if (removed != nullptr) {
        CHECK(removed->state == tdx::SeptState::REMOVED);
    }
    const tdx::PamtPage* released_large = validator.pamt().find(
        tdx::PamtLevel::LEVEL_2M, kHpa2M);
    const tdx::PamtPage* released_leaf = validator.pamt().find(
        tdx::PamtLevel::LEVEL_4K, kHpa2M);
    CHECK(released_large != nullptr);
    CHECK(released_leaf != nullptr);
    if (released_large != nullptr) {
        CHECK(released_large->type == tdx::PageType::PT_NDA);
        CHECK(released_large->owner == 0U);
    }
    if (released_leaf != nullptr) {
        CHECK(released_leaf->type == tdx::PageType::PT_NDA);
        CHECK(released_leaf->owner == 0U);
    }

    CHECK(validator.apply(
                  make_add(kTdB, 0x50000000U, kHpa2M, permissions))
              .ok());
}

void test_remove_before_track_is_rejected() {
    tdx::TdxValidator validator;
    CHECK(validator.apply(make_add(kTdA, kGpa2M, kHpa2M)).ok());
    tdx::Seamcall block = make_sized(
        tdx::SeamcallOp::BLOCK, kTdA, kGpa2M, kHpa2M,
        tdx::SeptPageSize::SIZE_4K);
    CHECK(validator.apply(block).ok());

    tdx::Seamcall remove = make_sized(
        tdx::SeamcallOp::REMOVE, kTdA, kGpa2M, kHpa2M,
        tdx::SeptPageSize::SIZE_4K);
    const tdx::StepResult result = validator.apply(remove);
    CHECK(!result.ok());
    CHECK(has_code(result, tdx::ViolationCode::EPOCH_NOT_INCREMENTED));
    CHECK(!result.violations.empty());
    if (!result.violations.empty()) {
        const tdx::Violation& violation = result.violations.front();
        CHECK(violation.step_index == 0U);
        CHECK(violation.conflicting_frame == kHpa2M);
        CHECK(violation.tlb.blocked_epoch == 1U);
        CHECK(violation.tlb.current_epoch == 1U);
        CHECK(!violation.tlb.tracked_after_block);
    }

    const tdx::SeptEntry* still_blocked =
        validator.sept().find(kTdA, kGpa2M);
    CHECK(still_blocked != nullptr);
    if (still_blocked != nullptr) {
        CHECK(still_blocked->state == tdx::SeptState::BLOCKED);
    }
    const tdx::PamtPage* still_assigned =
        validator.pamt().find(tdx::PamtLevel::LEVEL_4K, kHpa2M);
    CHECK(still_assigned != nullptr);
    if (still_assigned != nullptr) {
        CHECK(still_assigned->type == tdx::PageType::PT_REG);
    }

    CHECK(validator.apply(make_track(kTdA)).ok());
    CHECK(validator.apply(remove).ok());
}

void test_stale_vcpu_blocks_remove() {
    tdx::TdxValidator validator;
    validator.register_vcpu(7U, kTdA, 1U);
    CHECK(validator.apply(make_add(kTdA, kGpa2M, kHpa2M)).ok());
    CHECK(validator
              .apply(make_sized(tdx::SeamcallOp::BLOCK, kTdA, kGpa2M,
                                kHpa2M, tdx::SeptPageSize::SIZE_4K))
              .ok());
    CHECK(validator.apply(make_track(kTdA)).ok());

    tdx::Seamcall remove = make_sized(
        tdx::SeamcallOp::REMOVE, kTdA, kGpa2M, kHpa2M,
        tdx::SeptPageSize::SIZE_4K);
    remove.epoch = 2U;
    const tdx::StepResult result = validator.apply(remove);
    CHECK(!result.ok());
    CHECK(has_code(result, tdx::ViolationCode::ACTIVE_VCPU_IN_OLD_EPOCH));
    CHECK(!result.violations.empty());
    if (!result.violations.empty()) {
        const tdx::TlbEpochEvidence& evidence =
            result.violations.front().tlb;
        CHECK(evidence.tracked_after_block);
        CHECK(evidence.stale_vcpus.size() == 1U);
        if (!evidence.stale_vcpus.empty()) {
            CHECK(evidence.stale_vcpus.front().id == 7U);
            CHECK(evidence.stale_vcpus.front().epoch == 1U);
        }
        CHECK(evidence.current_epoch == 2U);
    }

    CHECK(validator.update_vcpu_epoch(7U, 2U));
    CHECK(validator.apply(remove).ok());
}

void test_cross_td_ownership_conflict() {
    tdx::TdxValidator validator;
    tdx::PamtPage owned;
    owned.level = tdx::PamtLevel::LEVEL_4K;
    owned.frame = kHpa2M;
    owned.type = tdx::PageType::PT_REG;
    owned.owner = kTdA;
    owned.bepoch = 1U;
    CHECK(validator.set_pamt_page(owned));

    const tdx::StepResult foreign =
        validator.apply(make_add(kTdB, kGpa2M, kHpa2M));
    CHECK(!foreign.ok());
    CHECK(has_code(foreign, tdx::ViolationCode::CROSS_TD_ALIAS));
    CHECK(!foreign.violations.empty());
    if (!foreign.violations.empty()) {
        CHECK(foreign.violations.front().conflicting_frame == kHpa2M);
    }

    const tdx::StepResult not_free =
        validator.apply(make_add(kTdA, kGpa2M, kHpa2M));
    CHECK(!not_free.ok());
    CHECK(has_code(not_free, tdx::ViolationCode::PAGE_NOT_FREE));

    tdx::TdxValidator mapped;
    CHECK(mapped.apply(make_add(kTdA, kGpa2M, kHpa2M)).ok());
    const tdx::StepResult alias =
        mapped.apply(make_add(kTdB, 0x50000000U, kHpa2M));
    CHECK(!alias.ok());
    CHECK(has_code(alias, tdx::ViolationCode::CROSS_TD_ALIAS));

    const tdx::StepResult duplicate =
        mapped.apply(make_add(kTdA, 0x50000000U, kHpa2M));
    CHECK(!duplicate.ok());
    CHECK(has_code(duplicate, tdx::ViolationCode::PAGE_NOT_FREE));

    tdx::TdxValidator aggregate;
    tdx::PamtPage aggregate_page;
    aggregate_page.level = tdx::PamtLevel::LEVEL_2M;
    aggregate_page.frame = kHpa2M;
    aggregate_page.type = tdx::PageType::PT_REG;
    aggregate_page.owner = kTdA;
    aggregate_page.bepoch = 1U;
    CHECK(aggregate.set_pamt_page(aggregate_page));
    const tdx::StepResult covered = aggregate.apply(
        make_add(kTdB, 0x50000000U, kHpa2M + tdx::kSize4K));
    CHECK(!covered.ok());
    CHECK(has_code(covered, tdx::ViolationCode::CROSS_TD_ALIAS));
}

void test_non_contiguous_promote_is_rejected() {
    tdx::TdxValidator validator;
    for (std::size_t index = 0U; index < tdx::kEntriesPerTable; ++index) {
        std::size_t physical_index = index;
        if (index == 0U) {
            physical_index = 1U;
        } else if (index == 1U) {
            physical_index = 0U;
        }
        const std::uint64_t offset =
            static_cast<std::uint64_t>(physical_index) * tdx::kSize4K;
        const std::uint64_t gpa_offset =
            static_cast<std::uint64_t>(index) * tdx::kSize4K;
        CHECK(validator
                  .apply(make_add(kTdA, kGpa2M + gpa_offset, kHpa2M + offset))
                  .ok());
    }

    tdx::Seamcall promote = make_sized(
        tdx::SeamcallOp::PROMOTE, kTdA, kGpa2M, kHpa2M,
        tdx::SeptPageSize::SIZE_2M);
    const tdx::StepResult result = validator.apply(promote);
    CHECK(!result.ok());
    CHECK(has_code(result, tdx::ViolationCode::CHILD_NOT_CONTIGUOUS));
    CHECK(validator.sept().find(kTdA, kGpa2M) != nullptr);
    if (validator.sept().find(kTdA, kGpa2M) != nullptr) {
        CHECK(validator.sept().find(kTdA, kGpa2M)->page_size ==
              tdx::SeptPageSize::SIZE_4K);
    }
}

void test_shared_bit_violation_and_step_index() {
    tdx::TdxValidator validator;
    std::vector<tdx::Seamcall> calls;
    calls.push_back(make_add(kTdA, kGpa2M, kHpa2M));

    const std::uint64_t shared_gpa =
        std::uint64_t{1} << validator.config().shared_bit_position;
    calls.push_back(make_add(kTdA, shared_gpa, kHpa2M + tdx::kSize4K));

    const tdx::ValidationReport report = validator.validate(calls);
    CHECK(!report.ok());
    CHECK(report.stopped_early);
    CHECK(report.steps.size() == 2U);
    CHECK(has_code(report, tdx::ViolationCode::SHARED_BIT_IN_PRIVATE));
    CHECK(report.first_violation() != nullptr);
    if (report.first_violation() != nullptr) {
        CHECK(report.first_violation()->step_index == 1U);
        CHECK(report.first_violation()->gpa == shared_gpa);
    }
    CHECK(validator.pamt().find(tdx::PamtLevel::LEVEL_4K, kHpa2M) == nullptr);

    tdx::TdxValidator five(tdx::TdxConfig::five_level());
    const std::uint64_t private_high =
        std::uint64_t{1} << 50U;
    CHECK(five.apply(make_add(kTdA, private_high, kHpa2M)).ok());
    const std::uint64_t shared_high = std::uint64_t{1} << 51U;
    const tdx::StepResult five_shared =
        five.apply(make_add(kTdA, shared_high, kHpa2M + tdx::kSize4K));
    CHECK(!five_shared.ok());
    CHECK(has_code(five_shared, tdx::ViolationCode::SHARED_BIT_IN_PRIVATE));
}

void test_nonempty_sept_table_cannot_be_reclaimed() {
    tdx::TdxValidator validator;
    tdx::Seamcall augment;
    augment.op = tdx::SeamcallOp::PAGE_AUG;
    augment.td = kTdA;
    augment.hpa = kHpa2M;
    augment.allocate_as = tdx::PageType::PT_EPT;
    augment.map_sept = false;
    CHECK(validator.apply(augment).ok());

    tdx::SeptTablePage table;
    table.td = kTdA;
    table.frame = kHpa2M;
    table.level = 1U;
    table.gpa_base = 0U;
    CHECK(validator.register_sept_table(table));
    CHECK(validator.set_sept_table_slot(kTdA, kHpa2M, 9U, true));

    tdx::Seamcall reclaim;
    reclaim.op = tdx::SeamcallOp::RECLAIM_SEPT_PAGE;
    reclaim.td = kTdA;
    reclaim.hpa = kHpa2M;
    tdx::StepResult result = validator.apply(reclaim);
    CHECK(!result.ok());
    CHECK(has_code(result, tdx::ViolationCode::NONEMPTY_SEPT_TABLE));

    CHECK(validator.set_sept_table_slot(kTdA, kHpa2M, 9U, false));
    result = validator.apply(reclaim);
    CHECK(result.ok());
    CHECK(validator.sept_tables().find(kTdA, kHpa2M) == nullptr);
    const tdx::PamtPage* freed =
        validator.pamt().find(tdx::PamtLevel::LEVEL_4K, kHpa2M);
    CHECK(freed != nullptr);
    if (freed != nullptr) {
        CHECK(freed->type == tdx::PageType::PT_NDA);
    }
}

void test_one_gigabyte_promote_demote() {
    tdx::TdxValidator validator;
    const tdx::Gpa gig_gpa = 0x8000000000U;
    const tdx::Frame gig_hpa = 0x20000000000U;
    for (std::size_t index = 0U; index < tdx::kEntriesPerTable; ++index) {
        const std::uint64_t offset =
            static_cast<std::uint64_t>(index) * tdx::kSize2M;
        tdx::PamtPage page;
        page.level = tdx::PamtLevel::LEVEL_2M;
        page.frame = gig_hpa + offset;
        page.type = tdx::PageType::PT_REG;
        page.owner = kTdA;
        page.bepoch = 1U;
        CHECK(validator.set_pamt_page(page));

        tdx::SeptEntry entry;
        entry.td = kTdA;
        entry.gpa = gig_gpa + offset;
        entry.hpa = gig_hpa + offset;
        entry.state = tdx::SeptState::MAPPED;
        entry.page_size = tdx::SeptPageSize::SIZE_2M;
        entry.epoch = 1U;
        std::string error;
        CHECK(validator.seed_sept_entry(entry, &error));
        CHECK(error.empty());
    }

    tdx::Seamcall promote = make_sized(
        tdx::SeamcallOp::PROMOTE, kTdA, gig_gpa, gig_hpa,
        tdx::SeptPageSize::SIZE_1G);
    CHECK(validator.apply(promote).ok());
    const tdx::SeptEntry* large = validator.sept().find(kTdA, gig_gpa);
    CHECK(large != nullptr);
    if (large != nullptr) {
        CHECK(large->page_size == tdx::SeptPageSize::SIZE_1G);
        CHECK(large->hpa == gig_hpa);
    }

    tdx::Seamcall demote = make_sized(
        tdx::SeamcallOp::DEMOTE, kTdA, gig_gpa, gig_hpa,
        tdx::SeptPageSize::SIZE_1G);
    CHECK(validator.apply(demote).ok());

    bool inherited = true;
    for (std::size_t index = 0U; index < tdx::kEntriesPerTable; ++index) {
        const std::uint64_t offset =
            static_cast<std::uint64_t>(index) * tdx::kSize2M;
        const tdx::SeptEntry* child =
            validator.sept().find(kTdA, gig_gpa + offset);
        if (child == nullptr ||
            child->page_size != tdx::SeptPageSize::SIZE_2M ||
            child->hpa != gig_hpa + offset) {
            inherited = false;
        }
    }
    CHECK(inherited);
}

void test_pending_child_rejects_promote() {
    tdx::TdxValidator validator;
    for (std::size_t index = 0U; index < tdx::kEntriesPerTable; ++index) {
        const std::uint64_t offset =
            static_cast<std::uint64_t>(index) * tdx::kSize4K;
        tdx::Seamcall add = make_add(kTdA, kGpa2M + offset, kHpa2M + offset);
        if (index == 17U) {
            add.initial_state = tdx::SeptState::PENDING;
        }
        CHECK(validator.apply(add).ok());
    }
    tdx::Seamcall promote = make_sized(
        tdx::SeamcallOp::PROMOTE, kTdA, kGpa2M, kHpa2M,
        tdx::SeptPageSize::SIZE_2M);
    const tdx::StepResult result = validator.apply(promote);
    CHECK(!result.ok());
    CHECK(has_code(result, tdx::ViolationCode::CHILD_STATE_NOT_MAPPED));
}

struct TestCase {
    const char* name;
    void (*run)();
};

}  // namespace

int main() {
    const std::vector<TestCase> tests{
        {"add_promote_demote_remove", test_add_promote_demote_remove},
        {"remove_before_track", test_remove_before_track_is_rejected},
        {"stale_vcpu_blocks_remove", test_stale_vcpu_blocks_remove},
        {"cross_td_ownership", test_cross_td_ownership_conflict},
        {"non_contiguous_promote", test_non_contiguous_promote_is_rejected},
        {"shared_bit_and_step_index", test_shared_bit_violation_and_step_index},
        {"nonempty_sept_table", test_nonempty_sept_table_cannot_be_reclaimed},
        {"one_gigabyte_promote_demote", test_one_gigabyte_promote_demote},
        {"pending_child_promote", test_pending_child_rejects_promote},
    };

    for (const TestCase& test : tests) {
        try {
            test.run();
        } catch (const std::exception& exception) {
            std::cerr << "unexpected exception in " << test.name << ": "
                      << exception.what() << '\n';
            ++g_failures;
        } catch (...) {
            std::cerr << "unexpected non-standard exception in " << test.name
                      << '\n';
            ++g_failures;
        }
    }

    if (g_failures != 0) {
        std::cerr << g_failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all " << tests.size() << " tests passed\n";
    return 0;
}
