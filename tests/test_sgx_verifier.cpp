#include "sgx_verifier/sgx_verifier.hpp"

#include <iostream>
#include <string>
#include <vector>

using namespace sgx_verify;

namespace {

constexpr uint64_t kBaseAddress = 0x0000000100000000ULL;
constexpr uint64_t kEnclaveSize = 0x0000000000100000ULL;
constexpr uint64_t kSecsPhysical = 0x0000000000100000ULL;
constexpr uint64_t kEnclaveBBase = 0x0000000500000000ULL;
constexpr uint64_t kEnclaveBSecsPhysical = 0x0000000000900000ULL;

struct TestHarness {
    int total = 0;
    int failed = 0;

    void check(bool condition, const char* expression, const char* file, int line) {
        ++total;
        if (!condition) {
            ++failed;
            std::cerr << "FAIL " << file << ':' << line << " CHECK(" << expression << ")\n";
        }
    }

    void check_report_ok(const Report& report, const char* file, int line) {
        ++total;
        if (!report.ok()) {
            ++failed;
            std::cerr << "FAIL " << file << ':' << line << " report is not clean\n"
                      << report.to_string();
        }
    }

    void check_code(const Report& report, IssueCode code, const char* file, int line) {
        ++total;
        if (!report.has_code(code)) {
            ++failed;
            std::cerr << "FAIL " << file << ':' << line << " expected issue "
                      << issue_code_name(code) << '\n' << report.to_string();
        }
    }
};

#define SGX_CHECK(harness, expression) \
    (harness).check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)
#define SGX_CHECK_OK(harness, report) \
    (harness).check_report_ok((report), __FILE__, __LINE__)
#define SGX_CHECK_CODE(harness, report, code) \
    (harness).check_code((report), (code), __FILE__, __LINE__)

Secs make_valid_secs() {
    Secs secs;
    secs.size = kEnclaveSize;
    secs.baseaddr = kBaseAddress;
    secs.ssa_frame_size_pages = 1;
    secs.attributes.flags = Attributes::kFlagMode64Bit;
    secs.attributes.xfrm = 0x0000000000000003ULL;
    return secs;
}

TcsDescriptor make_valid_tcs() {
    TcsDescriptor tcs;
    tcs.tcs_offset = 0x00010000ULL;
    tcs.ossa_offset = 0x00020000ULL;
    tcs.nssa = 2;
    tcs.cssa = 0;
    tcs.oentry_offset = 0x00001010ULL;
    tcs.ofsbase_offset = 0x00030000ULL;
    tcs.ogsbase_offset = 0x00031000ULL;
    return tcs;
}

EpcmRecord make_record(uint64_t physical,
                       uint64_t offset,
                       PageType type,
                       uint8_t permissions,
                       uint64_t owner = kSecsPhysical) {
    EpcmRecord record;
    record.epc_physical = physical;
    record.entry.valid = true;
    record.entry.type = type;
    record.entry.permissions = permissions;
    record.entry.enclave_secs = owner;
    record.entry.enclave_address = kBaseAddress + offset;
    return record;
}

SgxSnapshot make_compliant_snapshot(Policy policy = Policy{}) {
    SgxSnapshot snapshot;
    snapshot.policy = policy;

    EnclaveInstance enclave;
    enclave.secs_epc_physical = kSecsPhysical;
    enclave.secs = make_valid_secs();
    enclave.tcs.push_back(make_valid_tcs());
    snapshot.enclaves.push_back(enclave);

    snapshot.epcm.push_back(
            make_record(kSecsPhysical, 0x00000000ULL, PageType::Secs, kPermNone));
    snapshot.epcm.push_back(
            make_record(0x00200000ULL, 0x00010000ULL, PageType::Tcs, kPermNone));
    snapshot.epcm.push_back(
            make_record(0x00300000ULL, 0x00001000ULL, PageType::Reg,
                        kPermRead | kPermExecute));
    snapshot.epcm.push_back(
            make_record(0x00301000ULL, 0x00002000ULL, PageType::Reg,
                        kPermRead | kPermExecute));
    snapshot.epcm.push_back(
            make_record(0x00400000ULL, 0x00012000ULL, PageType::Reg,
                        kPermRead | kPermWrite));
    snapshot.epcm.push_back(
            make_record(0x00401000ULL, 0x00013000ULL, PageType::Reg,
                        kPermRead | kPermWrite));
    snapshot.epcm.push_back(
            make_record(0x00500000ULL, 0x00020000ULL, PageType::Reg,
                        kPermRead | kPermWrite));
    snapshot.epcm.push_back(
            make_record(0x00501000ULL, 0x00021000ULL, PageType::Reg,
                        kPermRead | kPermWrite));
    snapshot.epcm.push_back(
            make_record(0x00600000ULL, 0x00030000ULL, PageType::Reg,
                        kPermRead | kPermWrite));
    snapshot.epcm.push_back(
            make_record(0x00601000ULL, 0x00031000ULL, PageType::Reg,
                        kPermRead | kPermWrite));
    snapshot.epcm.push_back(
            make_record(0x00700000ULL, 0x00040000ULL, PageType::Va, kPermNone));
    return snapshot;
}

void test_compliant_sgx2_snapshot(TestHarness& harness) {
    SgxSnapshot snapshot = make_compliant_snapshot();
    SgxVerifier verifier(snapshot.policy);
    Report report = verifier.verify_snapshot(snapshot);
    SGX_CHECK_OK(harness, report);
}

void test_baseaddr_alignment_rejected(TestHarness& harness) {
    Secs secs = make_valid_secs();
    secs.baseaddr = kBaseAddress + 0x1000ULL;

    Report report = SgxVerifier{}.validate_secs(secs);
    SGX_CHECK_CODE(harness, report, IssueCode::BaseAddressAlignment);
}

void test_elrange_and_policy_checks(TestHarness& harness) {
    Policy small_range_policy;
    small_range_policy.elrange = ElRange{0, 0x00080000ULL};
    Report range_report = SgxVerifier(small_range_policy).validate_secs(make_valid_secs());
    SGX_CHECK_CODE(harness, range_report, IssueCode::ElRangeExceeded);

    Secs reserved = make_valid_secs();
    reserved.reserved_tail[64] = 1;
    SGX_CHECK_CODE(harness, SgxVerifier{}.validate_secs(reserved),
                   IssueCode::ReservedFieldNonZero);

    Secs debug_enclave = make_valid_secs();
    debug_enclave.attributes.flags |= Attributes::kFlagDebug;
    SGX_CHECK_CODE(harness, SgxVerifier{}.validate_secs(debug_enclave),
                   IssueCode::DebugPolicyViolation);

    Secs non64 = make_valid_secs();
    non64.attributes.flags &= ~Attributes::kFlagMode64Bit;
    SGX_CHECK_CODE(harness, SgxVerifier{}.validate_secs(non64),
                   IssueCode::Mode64PolicyViolation);

    Policy debug_allowed;
    debug_allowed.debug = DebugPolicy::Allow;
    SGX_CHECK_OK(harness, SgxVerifier(debug_allowed).validate_secs(debug_enclave));

    Policy debug_required;
    debug_required.debug = DebugPolicy::Require;
    SGX_CHECK_OK(harness, SgxVerifier(debug_required).validate_secs(debug_enclave));
    SGX_CHECK_CODE(harness, SgxVerifier(debug_required).validate_secs(make_valid_secs()),
                   IssueCode::DebugPolicyViolation);
}

void test_ssa_overlaps_code_rejected(TestHarness& harness) {
    SgxSnapshot snapshot = make_compliant_snapshot();
    TcsDescriptor& tcs = snapshot.enclaves[0].tcs[0];
    tcs.ossa_offset = 0x00001000ULL;
    tcs.nssa = 1;

    Report report = SgxVerifier(snapshot.policy).verify_snapshot(snapshot);
    SGX_CHECK_CODE(harness, report, IssueCode::StructuralCodeOverlap);
    SGX_CHECK_CODE(harness, report, IssueCode::LayoutOverlap);
}

void test_tcs_and_offset_violations(TestHarness& harness) {
    SgxSnapshot snapshot = make_compliant_snapshot();
    for (EpcmRecord& record : snapshot.epcm) {
        if (record.epc_physical == 0x00200000ULL) {
            record.entry.permissions = kPermRead;
        }
    }
    Report tcs_permission_report = SgxVerifier(snapshot.policy).verify_snapshot(snapshot);
    SGX_CHECK_CODE(harness, tcs_permission_report, IssueCode::TypePermissionViolation);

    Secs secs = make_valid_secs();
    TcsDescriptor tcs = make_valid_tcs();
    tcs.ogsbase_offset = kEnclaveSize;
    Report offset_report = SgxVerifier{}.validate_layout(secs, {tcs}, nullptr);
    SGX_CHECK_CODE(harness, offset_report, IssueCode::OffsetOutOfRange);

    tcs.ogsbase_offset = 0x00031001ULL;
    Report alignment_report = SgxVerifier{}.validate_layout(secs, {tcs}, nullptr);
    SGX_CHECK_CODE(harness, alignment_report, IssueCode::OffsetNotPageAligned);
}

void test_wx_conflict_rejected(TestHarness& harness) {
    SgxSnapshot snapshot = make_compliant_snapshot();
    for (EpcmRecord& record : snapshot.epcm) {
        if (record.epc_physical == 0x00300000ULL) {
            record.entry.permissions = kPermRead | kPermWrite | kPermExecute;
        }
    }
    Report report = SgxVerifier(snapshot.policy).verify_snapshot(snapshot);
    SGX_CHECK_CODE(harness, report, IssueCode::WxConflict);
}

void test_cross_enclave_alias_rejected(TestHarness& harness) {
    SgxSnapshot snapshot = make_compliant_snapshot();
    snapshot.epcm.push_back(make_record(
            0x00300000ULL, 0x00005000ULL, PageType::Reg,
            kPermRead | kPermExecute, kEnclaveBSecsPhysical));

    Report report = SgxVerifier{}.validate_epcm(snapshot.epcm);
    SGX_CHECK_CODE(harness, report, IssueCode::CrossEnclavePageAlias);

    Sgx2Auditor auditor;
    SGX_CHECK_OK(harness, auditor.register_secs(kSecsPhysical, make_valid_secs()));
    Secs enclave_b = make_valid_secs();
    enclave_b.baseaddr = kEnclaveBBase;
    SGX_CHECK_OK(harness, auditor.register_secs(kEnclaveBSecsPhysical, enclave_b));

    SGX_CHECK_OK(harness, auditor.eaug(
            0x00800000ULL, kSecsPhysical, kBaseAddress + 0x00060000ULL,
            kPermRead | kPermWrite));
    Report alias_report = auditor.eaug(
            0x00800000ULL, kEnclaveBSecsPhysical, kEnclaveBBase + 0x0001000ULL,
            kPermRead);
    SGX_CHECK_CODE(harness, alias_report, IssueCode::CrossEnclavePageAlias);
}

void test_pending_execution_requires_eaccept(TestHarness& harness) {
    Sgx2Auditor auditor;
    SGX_CHECK_OK(harness, auditor.register_secs(kSecsPhysical, make_valid_secs()));

    Report added = auditor.eaug(
            0x00810000ULL, kSecsPhysical, kBaseAddress + 0x00060000ULL,
            kPermRead | kPermWrite);
    SGX_CHECK_OK(harness, added);

    const EpcmEntry pending = auditor.page(0x00810000ULL)->epcm;
    Report bypass = audit_permission_transition(
            pending, kPermRead | kPermExecute, false);
    SGX_CHECK_CODE(harness, bypass, IssueCode::PendingAcceptRequired);

    Report accepted = auditor.eaccept(0x00810000ULL, kPermRead | kPermExecute);
    SGX_CHECK_OK(harness, accepted);
    const PageWorkflow* accepted_page = auditor.page(0x00810000ULL);
    SGX_CHECK(harness, accepted_page != nullptr);
    SGX_CHECK(harness, accepted_page->epcm.pending == false);
    SGX_CHECK(harness, accepted_page->epcm.permissions ==
                             (kPermRead | kPermExecute));

    SGX_CHECK_OK(harness, auditor.eaug(
            0x00811000ULL, kSecsPhysical, kBaseAddress + 0x00061000ULL,
            kPermRead | kPermWrite));
    Report wx_accept = auditor.eaccept(0x00811000ULL, kPermAll);
    SGX_CHECK_CODE(harness, wx_accept, IssueCode::WxConflict);
    SGX_CHECK(harness, auditor.page(0x00811000ULL)->epcm.pending);
}

void test_permission_restriction_is_monotonic(TestHarness& harness) {
    SgxSnapshot snapshot = make_compliant_snapshot();
    Sgx2Auditor auditor(snapshot.policy);
    SGX_CHECK_OK(harness, auditor.load_snapshot(snapshot));

    Report relaxation = auditor.modpr(
            0x00300000ULL, kPermRead | kPermWrite);
    SGX_CHECK_CODE(harness, relaxation, IssueCode::PermissionRelaxationRejected);
    SGX_CHECK(harness, auditor.page(0x00300000ULL)->epcm.permissions ==
                             (kPermRead | kPermExecute));

    Report wx_change = auditor.modpr(0x00400000ULL, kPermAll);
    SGX_CHECK_CODE(harness, wx_change, IssueCode::WxConflict);

    Report restrict = auditor.modpr(0x00300000ULL, kPermRead);
    SGX_CHECK_OK(harness, restrict);
    SGX_CHECK(harness, auditor.page(0x00300000ULL)->epcm.permissions == kPermRead);
    SGX_CHECK(harness, auditor.page(0x00300000ULL)->epcm.restriction_in_progress);
}

void test_early_remove_without_etrack_rejected(TestHarness& harness) {
    SgxSnapshot snapshot = make_compliant_snapshot();
    Sgx2Auditor auditor(snapshot.policy);
    SGX_CHECK_OK(harness, auditor.load_snapshot(snapshot));

    SGX_CHECK_OK(harness, auditor.modpr(0x00400000ULL, kPermRead));
    SGX_CHECK_OK(harness, auditor.modt_trim(0x00400000ULL));
    SGX_CHECK_OK(harness, auditor.eblock(0x00400000ULL));

    Report early_remove = auditor.eremove(0x00400000ULL);
    SGX_CHECK_CODE(harness, early_remove, IssueCode::EtrackRequired);
    SGX_CHECK(harness, auditor.page(0x00400000ULL)->epcm.valid);

    Report early_writeback = auditor.ewb(0x00400000ULL);
    SGX_CHECK_CODE(harness, early_writeback, IssueCode::EtrackRequired);
    SGX_CHECK(harness, auditor.page(0x00400000ULL)->epcm.valid);
}

void test_quiesced_lifecycle_and_safe_reuse(TestHarness& harness) {
    SgxSnapshot snapshot = make_compliant_snapshot();
    Sgx2Auditor auditor(snapshot.policy);
    SGX_CHECK_OK(harness, auditor.load_snapshot(snapshot));

    SGX_CHECK_OK(harness, auditor.modpr(0x00401000ULL, kPermRead));
    SGX_CHECK_OK(harness, auditor.modt_trim(0x00401000ULL));
    SGX_CHECK_OK(harness, auditor.eblock(0x00401000ULL));
    SGX_CHECK_OK(harness, auditor.etrack(0x00401000ULL, {101, 102}));

    const uint64_t epoch = auditor.page(0x00401000ULL)->track_epoch;
    SGX_CHECK_CODE(harness, auditor.eremove(0x00401000ULL),
                   IssueCode::OldEpochThreadsActive);

    SGX_CHECK_OK(harness, auditor.thread_exit(epoch, 101));
    SGX_CHECK_CODE(harness, auditor.eremove(0x00401000ULL),
                   IssueCode::OldEpochThreadsActive);

    SGX_CHECK_OK(harness, auditor.thread_exit(epoch, 102));
    SGX_CHECK_OK(harness, auditor.accept_trim(0x00401000ULL));
    SGX_CHECK_OK(harness, auditor.eremove(0x00401000ULL));

    const PageWorkflow* removed = auditor.page(0x00401000ULL);
    SGX_CHECK(harness, removed != nullptr);
    SGX_CHECK(harness, removed->epcm.valid == false);
    SGX_CHECK(harness, removed->state == WorkflowState::Removed);

    SGX_CHECK_OK(harness, auditor.eblock(0x00600000ULL));
    SGX_CHECK_OK(harness, auditor.etrack(0x00600000ULL, {201}));
    const uint64_t wb_epoch = auditor.page(0x00600000ULL)->track_epoch;
    SGX_CHECK_CODE(harness, auditor.ewb(0x00600000ULL),
                   IssueCode::OldEpochThreadsActive);
    SGX_CHECK_OK(harness, auditor.thread_exit(wb_epoch, 201));
    SGX_CHECK_OK(harness, auditor.ewb(0x00600000ULL));
    SGX_CHECK(harness, auditor.page(0x00600000ULL)->state ==
                             WorkflowState::WrittenBack);

    Secs enclave_b = make_valid_secs();
    enclave_b.baseaddr = kEnclaveBBase;
    SGX_CHECK_OK(harness, auditor.register_secs(kEnclaveBSecsPhysical, enclave_b));
    Report reuse = auditor.eaug(
            0x00401000ULL, kEnclaveBSecsPhysical, kEnclaveBBase + 0x00070000ULL,
            kPermRead | kPermWrite);
    SGX_CHECK_OK(harness, reuse);
    SGX_CHECK(harness, auditor.page(0x00401000ULL)->epcm.enclave_secs ==
                             kEnclaveBSecsPhysical);
}

void test_reclamation_gate_rules(TestHarness& harness) {
    ReclamationGate gate;
    SGX_CHECK_CODE(harness, audit_reclamation_gate(gate, ReclamationKind::ERemove),
                   IssueCode::EtrackRequired);
    SGX_CHECK_CODE(harness, audit_reclamation_gate(gate, ReclamationKind::EWriteBack),
                   IssueCode::EtrackRequired);

    gate.etrack_issued = true;
    gate.etrack_completed = false;
    SGX_CHECK_CODE(harness, audit_reclamation_gate(gate, ReclamationKind::ERemove),
                   IssueCode::EtrackIncomplete);

    gate.etrack_completed = true;
    SGX_CHECK_CODE(harness, audit_reclamation_gate(gate, ReclamationKind::ERemove),
                   IssueCode::OldEpochThreadsActive);

    gate.old_epoch_quiesced = true;
    gate.remaining_old_epoch_threads = 0;
    SGX_CHECK_OK(harness, audit_reclamation_gate(gate, ReclamationKind::ERemove));

    SGX_CHECK_CODE(harness, audit_reclamation_gate(gate, ReclamationKind::EWriteBack),
                   IssueCode::PageNotBlocked);
    gate.page_blocked = true;
    SGX_CHECK_OK(harness, audit_reclamation_gate(gate, ReclamationKind::EWriteBack));

    gate.trim_page = true;
    SGX_CHECK_CODE(harness, audit_reclamation_gate(gate, ReclamationKind::ERemove),
                   IssueCode::AcceptRequiredBeforeReclaim);
    gate.trim_accepted = true;
    SGX_CHECK_OK(harness, audit_reclamation_gate(gate, ReclamationKind::ERemove));
}

void test_epcm_state_bits_and_sequence_order(TestHarness& harness) {
    EpcmRecord active_transition = make_record(
            0x00820000ULL, 0x00080000ULL, PageType::Reg,
            kPermRead | kPermWrite);
    active_transition.entry.blocked = true;
    active_transition.entry.modified = true;
    SGX_CHECK_OK(harness, SgxVerifier{}.validate_epcm({active_transition}));

    EpcmRecord stale_invalid;
    stale_invalid.epc_physical = 0x00821000ULL;
    stale_invalid.entry.valid = false;
    stale_invalid.entry.blocked = true;
    SGX_CHECK_CODE(harness, SgxVerifier{}.validate_epcm({stale_invalid}),
                   IssueCode::PageStateInvalid);

    SgxSnapshot snapshot = make_compliant_snapshot();
    Sgx2Auditor auditor(snapshot.policy);
    SGX_CHECK_OK(harness, auditor.load_snapshot(snapshot));

    SGX_CHECK_OK(harness, auditor.modt_trim(0x00400000ULL));
    SGX_CHECK_OK(harness, auditor.etrack(0x00400000ULL, {}));
    SGX_CHECK_OK(harness, auditor.eblock(0x00400000ULL));
    SGX_CHECK_OK(harness, auditor.accept_trim(0x00400000ULL));
    Report out_of_order = auditor.eremove(0x00400000ULL);
    SGX_CHECK_CODE(harness, out_of_order, IssueCode::SequenceOrderViolation);
    SGX_CHECK(harness, auditor.page(0x00400000ULL)->epcm.valid);
}

using TestFunction = void (*)(TestHarness&);

struct TestCase {
    const char* name;
    TestFunction function;
};

const std::vector<TestCase> kTests = {
        {"compliant SGX2 snapshot and layout", test_compliant_sgx2_snapshot},
        {"BASEADDR SIZE alignment", test_baseaddr_alignment_rejected},
        {"ELRANGE reserved attributes policy", test_elrange_and_policy_checks},
        {"SSA overlaps executable code", test_ssa_overlaps_code_rejected},
        {"TCS permissions and offset bounds", test_tcs_and_offset_violations},
        {"PT_REG W+X violation", test_wx_conflict_rejected},
        {"cross-enclave EPC page alias", test_cross_enclave_alias_rejected},
        {"PENDING execution requires EACCEPT", test_pending_execution_requires_eaccept},
        {"EMODPR permission restriction monotonicity",
         test_permission_restriction_is_monotonic},
        {"EREMOVE/EWB before ETRACK", test_early_remove_without_etrack_rejected},
        {"ETRACK epoch quiescence and safe reuse", test_quiesced_lifecycle_and_safe_reuse},
        {"reclamation gate unit rules", test_reclamation_gate_rules},
        {"EPCM state bits and operation ordering", test_epcm_state_bits_and_sequence_order},
};

} // namespace

int main() {
    TestHarness harness;
    for (const TestCase& test_case : kTests) {
        std::cout << "[ RUN      ] " << test_case.name << '\n';
        test_case.function(harness);
        std::cout << "[ DONE     ] " << test_case.name << '\n';
    }

    std::cout << "\nSGX verifier tests: " << harness.total << " checks, "
              << harness.failed << " failures\n";
    return harness.failed == 0 ? 0 : 1;
}
