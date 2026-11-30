#include "sgx_audit/epcm_audit.h"

#include <cstdint>
#include <iostream>
#include <vector>

namespace {

using sgx_audit::AuditReport;
using sgx_audit::EdmmEvent;
using sgx_audit::EdmmOp;
using sgx_audit::EpcmPage;
using sgx_audit::ErrorCode;
using sgx_audit::PageType;
using sgx_audit::Secs;
using sgx_audit::SecInfo;
using sgx_audit::Snapshot;
using sgx_audit::TcsConfig;

constexpr std::uint64_t kBase = 0x10000000ULL;
constexpr std::uint64_t kSize = 0x10000ULL;
constexpr std::uint64_t kEnclave = kBase;

int g_failures = 0;

void check_impl(bool condition, const char* expression, int line) {
    if (condition) {
        return;
    }
    std::cerr << "FAIL line " << line << ": " << expression << '\n';
    ++g_failures;
}

#define CHECK(expression) check_impl((expression), #expression, __LINE__)

void print_report(const AuditReport& report) {
    for (const auto& diagnostic : report.diagnostics()) {
        std::cerr << "  " << sgx_audit::to_string(diagnostic.code);
        if (diagnostic.event_scoped) {
            std::cerr << " [event " << diagnostic.event_index << ']';
        }
        std::cerr << ": " << diagnostic.detail << '\n';
    }
}

void expect_ok(const AuditReport& report, const char* label) {
    if (report.ok()) {
        return;
    }
    std::cerr << "FAIL [" << label << "]: expected a clean audit\n";
    print_report(report);
    ++g_failures;
}

void expect_has(const AuditReport& report,
                ErrorCode code,
                const char* label) {
    if (report.contains(code)) {
        return;
    }
    std::cerr << "FAIL [" << label << "]: missing "
              << sgx_audit::to_string(code) << '\n';
    print_report(report);
    ++g_failures;
}

EpcmPage make_page(std::uint64_t offset,
                   PageType type,
                   bool r,
                   bool w,
                   bool x) {
    EpcmPage page;
    page.address = kBase + offset;
    page.enclave_secs = kEnclave;
    page.pt = type;
    page.valid = true;
    page.r = r;
    page.w = w;
    page.x = x;
    return page;
}

Snapshot make_legal_enclave() {
    Snapshot snapshot;

    Secs secs;
    secs.enclave_secs = kEnclave;
    secs.base_addr = kBase;
    secs.size = kSize;
    secs.initialized = true;
    snapshot.secs.push_back(secs);

    snapshot.pages.push_back(
        make_page(0x0000ULL, PageType::Secs, false, false, false));
    snapshot.pages.push_back(
        make_page(0x1000ULL, PageType::Tcs, false, false, false));
    snapshot.pages.push_back(
        make_page(0x2000ULL, PageType::Reg, true, false, true));
    snapshot.pages.push_back(
        make_page(0x3000ULL, PageType::Reg, true, true, false));
    snapshot.pages.push_back(
        make_page(0x4000ULL, PageType::Reg, true, true, false));
    snapshot.pages.push_back(
        make_page(0x5000ULL, PageType::Reg, true, true, false));

    TcsConfig tcs;
    tcs.enclave_secs = kEnclave;
    tcs.address = kBase + 0x1000ULL;
    tcs.oentry = 0x2000ULL;
    tcs.ossa = 0x4000ULL;
    tcs.nssa = 2U;
    tcs.cssa = 0U;
    tcs.ofsbase = 0x3000ULL;
    tcs.ogsbase = 0x3000ULL;
    snapshot.tcs.push_back(tcs);

    return snapshot;
}

EpcmPage* find_page(Snapshot& snapshot, std::uint64_t address) {
    for (auto& page : snapshot.pages) {
        if (page.enclave_secs == kEnclave && page.address == address) {
            return &page;
        }
    }
    return nullptr;
}

EdmmEvent page_event(EdmmOp op,
                     std::uint64_t address,
                     PageType type,
                     bool r,
                     bool w,
                     bool x) {
    EdmmEvent event;
    event.op = op;
    event.enclave_secs = kEnclave;
    event.address = address;
    event.secinfo.page_type = type;
    event.secinfo.r = r;
    event.secinfo.w = w;
    event.secinfo.x = x;
    return event;
}

EdmmEvent etrack_event() {
    EdmmEvent event;
    event.op = EdmmOp::Etrack;
    event.enclave_secs = kEnclave;
    return event;
}

void test_legal_snapshot() {
    const Snapshot snapshot = make_legal_enclave();
    expect_ok(sgx_audit::validate_snapshot(snapshot),
              "legal SGX2 snapshot");
}

void test_legal_edmm_replay() {
    const Snapshot initial = make_legal_enclave();
    const std::uint64_t augmented = kBase + 0x7000ULL;
    const std::vector<EdmmEvent> events{
        page_event(EdmmOp::Eaug, augmented, PageType::Reg, true, true, false),
        page_event(EdmmOp::Eaccept, augmented, PageType::Reg, true, true,
                   false),
        page_event(EdmmOp::Emodpr, kBase + 0x3000ULL, PageType::Reg, true,
                   false, false),
        page_event(EdmmOp::Eblock, kBase + 0x3000ULL, PageType::Reg, true,
                   true, false),
        etrack_event(),
        page_event(EdmmOp::Eaccept, kBase + 0x3000ULL, PageType::Reg, true,
                   false, false),
    };

    Snapshot final_snapshot;
    const AuditReport report =
        sgx_audit::audit_edmm(initial, events, final_snapshot);
    expect_ok(report, "legal EAUG and EMODPR EDMM replay");

    const EpcmPage* augmented_page = find_page(final_snapshot, augmented);
    CHECK(augmented_page != nullptr);
    if (augmented_page != nullptr) {
        CHECK(augmented_page->valid);
        CHECK(augmented_page->pt == PageType::Reg);
        CHECK(!augmented_page->pending);
        CHECK(augmented_page->r);
        CHECK(augmented_page->w);
        CHECK(!augmented_page->x);
    }

    const EpcmPage* data_page = find_page(final_snapshot, kBase + 0x3000ULL);
    CHECK(data_page != nullptr);
    if (data_page != nullptr) {
        CHECK(data_page->r);
        CHECK(!data_page->w);
        CHECK(!data_page->x);
        CHECK(!data_page->pr);
        CHECK(!data_page->blocked);
    }
}

void test_legal_emodt_remove_lifecycle() {
    const Snapshot initial = make_legal_enclave();
    const std::uint64_t target = kBase + 0x3000ULL;
    const std::vector<EdmmEvent> events{
        page_event(EdmmOp::Emodt, target, PageType::Trim, true, true, false),
        page_event(EdmmOp::Eblock, target, PageType::Reg, true, true, false),
        etrack_event(),
        page_event(EdmmOp::Eaccept, target, PageType::Trim, true, true, false),
        page_event(EdmmOp::Eremove, target, PageType::Reg, true, true, false),
    };

    Snapshot final_snapshot;
    const AuditReport report =
        sgx_audit::audit_edmm(initial, events, final_snapshot);
    expect_ok(report, "legal EMODT/EREMOVE lifecycle");

    const EpcmPage* removed = find_page(final_snapshot, target);
    CHECK(removed != nullptr);
    if (removed != nullptr) {
        CHECK(!removed->valid);
    }
}

void test_epcm_invariants() {
    {
        Snapshot snapshot = make_legal_enclave();
        EpcmPage* data = find_page(snapshot, kBase + 0x3000ULL);
        CHECK(data != nullptr);
        if (data != nullptr) {
            data->r = false;
            data->w = true;
        }
        expect_has(sgx_audit::validate_snapshot(snapshot),
                   ErrorCode::EpcmWriteWithoutRead, "W && !R");
    }
    {
        Snapshot snapshot = make_legal_enclave();
        EpcmPage* data = find_page(snapshot, kBase + 0x3000ULL);
        CHECK(data != nullptr);
        if (data != nullptr) {
            data->w = true;
            data->x = true;
        }
        expect_has(sgx_audit::validate_snapshot(snapshot),
                   ErrorCode::EpcmWxViolation, "strict W^X");
    }
    {
        Snapshot snapshot = make_legal_enclave();
        const EpcmPage* data = find_page(snapshot, kBase + 0x3000ULL);
        CHECK(data != nullptr);
        if (data != nullptr) {
            snapshot.pages.push_back(*data);
        }
        expect_has(sgx_audit::validate_snapshot(snapshot),
                   ErrorCode::EpcmDuplicateAddress, "duplicate linear address");
    }
    {
        Snapshot snapshot = make_legal_enclave();
        EpcmPage foreign =
            make_page(0x6000ULL, PageType::Reg, true, true, false);
        foreign.enclave_secs = 0xDEADBEEFULL;
        snapshot.pages.push_back(foreign);
        expect_has(sgx_audit::validate_snapshot(snapshot),
                   ErrorCode::UnknownEnclaveSecs,
                   "unknown ENCLAVESECS reference");
    }
    {
        Snapshot snapshot = make_legal_enclave();
        EpcmPage* tcs = find_page(snapshot, kBase + 0x1000ULL);
        CHECK(tcs != nullptr);
        if (tcs != nullptr) {
            tcs->r = true;
        }
        expect_has(sgx_audit::validate_snapshot(snapshot),
                   ErrorCode::SecsTcsPermissionsNonzero,
                   "PT_TCS permission bits");
    }
}

void test_secs_layout() {
    {
        Snapshot snapshot;
        Secs secs;
        secs.enclave_secs = kEnclave;
        secs.base_addr = kBase;
        secs.size = 0x1800ULL;
        secs.initialized = true;
        snapshot.secs.push_back(secs);
        expect_has(sgx_audit::validate_snapshot(snapshot),
                   ErrorCode::SecsInvalidSize, "non-power-of-two SECS size");
    }
    {
        Snapshot snapshot;
        Secs secs;
        secs.enclave_secs = kEnclave;
        secs.base_addr = 0x10004000ULL;
        secs.size = 0x8000ULL;
        secs.initialized = true;
        snapshot.secs.push_back(secs);
        expect_has(sgx_audit::validate_snapshot(snapshot),
                   ErrorCode::SecsInvalidAlignment, "unaligned SECS base");
    }
    {
        Snapshot snapshot;
        Secs secs;
        secs.enclave_secs = kEnclave;
        secs.base_addr = 0xFFFFFFFFFFFFE000ULL;
        secs.size = 0x2000ULL;
        secs.initialized = true;
        snapshot.secs.push_back(secs);
        expect_has(sgx_audit::validate_snapshot(snapshot),
                   ErrorCode::SecsRangeOverflow, "overflowing SECS fence");
    }
}

void test_edmm_rejections() {
    {
        Snapshot initial = make_legal_enclave();
        const std::vector<EdmmEvent> events{
            page_event(EdmmOp::Emodpr, kBase + 0x3000ULL, PageType::Reg,
                       true, true, true),
        };
        expect_has(sgx_audit::audit_edmm(initial, events),
                   ErrorCode::EmodprPrivilegeEscalation,
                   "EMODPR reverse privilege escalation");
    }
    {
        const Snapshot initial = make_legal_enclave();
        const std::vector<EdmmEvent> events{
            page_event(EdmmOp::Emodpr, kBase + 0x3000ULL, PageType::Reg,
                       true, false, false),
            page_event(EdmmOp::Eblock, kBase + 0x3000ULL, PageType::Reg,
                       true, true, false),
            page_event(EdmmOp::Eaccept, kBase + 0x3000ULL, PageType::Reg,
                       true, false, false),
        };
        const AuditReport report = sgx_audit::audit_edmm(initial, events);
        expect_has(report, ErrorCode::MissingEtrackTlbBarrier,
                   "EMODPR missing ETRACK");
        expect_has(report, ErrorCode::UnacceptedPermissionChange,
                   "EMODPR missing ETRACK final state");
    }
    {
        Snapshot initial = make_legal_enclave();
        constexpr std::uint64_t kOtherEnclave = 0x10020000ULL;
        Secs other_secs;
        other_secs.enclave_secs = kOtherEnclave;
        other_secs.base_addr = kOtherEnclave;
        other_secs.size = kSize;
        other_secs.initialized = true;
        initial.secs.push_back(other_secs);
        EpcmPage other_page;
        other_page.address = kOtherEnclave + 0x1000ULL;
        other_page.enclave_secs = kOtherEnclave;
        other_page.pt = PageType::Reg;
        other_page.valid = true;
        other_page.r = true;
        other_page.w = true;
        initial.pages.push_back(other_page);

        EdmmEvent other_track;
        other_track.op = EdmmOp::Etrack;
        other_track.enclave_secs = kOtherEnclave;
        const std::vector<EdmmEvent> events{
            page_event(EdmmOp::Emodpr, kBase + 0x3000ULL, PageType::Reg,
                       true, false, false),
            page_event(EdmmOp::Eblock, kBase + 0x3000ULL, PageType::Reg,
                       true, true, false),
            other_track,
            page_event(EdmmOp::Eaccept, kBase + 0x3000ULL, PageType::Reg,
                       true, false, false),
        };
        expect_has(sgx_audit::audit_edmm(initial, events),
                   ErrorCode::MissingEtrackTlbBarrier,
                   "ETRACK is scoped to one enclave");
    }
    {
        const Snapshot initial = make_legal_enclave();
        const std::vector<EdmmEvent> events{
            page_event(EdmmOp::Emodpr, kBase + 0x3000ULL, PageType::Reg,
                       true, false, false),
            page_event(EdmmOp::Eblock, kBase + 0x3000ULL, PageType::Reg,
                       true, true, false),
            etrack_event(),
        };
        expect_has(sgx_audit::audit_edmm(initial, events),
                   ErrorCode::UnacceptedPermissionChange,
                   "EMODPR missing EACCEPT");
    }
    {
        const Snapshot initial = make_legal_enclave();
        const std::vector<EdmmEvent> events{
            page_event(EdmmOp::Emodt, kBase + 0x3000ULL, PageType::Trim,
                       true, true, false),
            page_event(EdmmOp::Eremove, kBase + 0x3000ULL, PageType::Trim,
                       true, true, false),
        };
        const AuditReport report = sgx_audit::audit_edmm(initial, events);
        expect_has(report, ErrorCode::PrematureEremoveViolation,
                   "EMODT premature EREMOVE");
        expect_has(report, ErrorCode::DanglingModifiedPage,
                   "EMODT modified page remains");
    }
    {
        Snapshot initial = make_legal_enclave();
        initial.secs[0].initialized = false;
        const std::vector<EdmmEvent> events{
            page_event(EdmmOp::Eaug, kBase + 0x7000ULL, PageType::Reg, true,
                       true, false),
        };
        expect_has(sgx_audit::audit_edmm(initial, events),
                   ErrorCode::EaugRequiresInitializedEnclave,
                   "EAUG on uninitialized enclave");
    }
    {
        const Snapshot initial = make_legal_enclave();
        const std::vector<EdmmEvent> events{
            page_event(EdmmOp::Eaug, kBase + 0x7000ULL, PageType::Reg, true,
                       true, true),
        };
        expect_has(sgx_audit::audit_edmm(initial, events),
                   ErrorCode::EaugInvalidPermissions,
                   "EAUG executable initial permissions");
    }
    {
        const Snapshot initial = make_legal_enclave();
        const std::vector<EdmmEvent> events{
            page_event(EdmmOp::Eaug, kBase + 0x3000ULL, PageType::Reg, true,
                       true, false),
        };
        expect_has(sgx_audit::audit_edmm(initial, events),
                   ErrorCode::EaugAddressInUse, "EAUG occupied address");
    }
    {
        const Snapshot initial = make_legal_enclave();
        const std::vector<EdmmEvent> events{
            page_event(EdmmOp::Eaug, kBase + kSize, PageType::Reg, true,
                       true, false),
        };
        expect_has(sgx_audit::audit_edmm(initial, events),
                   ErrorCode::EaugOutsideEnclave, "EAUG outside fence");
    }
    {
        const Snapshot initial = make_legal_enclave();
        const std::vector<EdmmEvent> events{
            page_event(EdmmOp::Eaug, kBase + 0x7000ULL, PageType::Reg, true,
                       true, false),
            page_event(EdmmOp::Emodpr, kBase + 0x7000ULL, PageType::Reg,
                       false, false, false),
        };
        expect_has(sgx_audit::audit_edmm(initial, events),
                   ErrorCode::EmodprInvalidPageState,
                   "EMODPR on PENDING EAUG page");
    }
    {
        const Snapshot initial = make_legal_enclave();
        const std::vector<EdmmEvent> events{
            page_event(EdmmOp::Eaug, kBase + 0x7000ULL, PageType::Reg, true,
                       true, false),
            page_event(EdmmOp::Eaccept, kBase + 0x7000ULL, PageType::Reg,
                       true, false, false),
        };
        expect_has(sgx_audit::audit_edmm(initial, events),
                   ErrorCode::EacceptSecinfoMismatch,
                   "EACCEPT SECINFO mismatch");
    }
}

void test_tcs_closure() {
    {
        Snapshot snapshot = make_legal_enclave();
        snapshot.tcs[0].oentry = 0x3000ULL;
        expect_has(sgx_audit::validate_snapshot(snapshot),
                   ErrorCode::TcsInvalidEntryPage,
                   "TCS OENTRY into writable page");
    }
    {
        Snapshot snapshot = make_legal_enclave();
        EpcmPage* code = find_page(snapshot, kBase + 0x2000ULL);
        CHECK(code != nullptr);
        if (code != nullptr) {
            code->pending = true;
        }
        const AuditReport report = sgx_audit::validate_snapshot(snapshot);
        expect_has(report, ErrorCode::PendingExecutablePage,
                   "executable PENDING page");
        expect_has(report, ErrorCode::TcsInvalidEntryPage,
                   "TCS OENTRY into PENDING page");
    }
    {
        Snapshot snapshot = make_legal_enclave();
        EpcmPage* ssa = find_page(snapshot, kBase + 0x4000ULL);
        CHECK(ssa != nullptr);
        if (ssa != nullptr) {
            ssa->x = true;
        }
        expect_has(sgx_audit::validate_snapshot(snapshot),
                   ErrorCode::TcsInvalidSsaPage, "invalid SSA frame page");
    }
    {
        Snapshot snapshot = make_legal_enclave();
        snapshot.tcs[0].oentry = kSize;
        expect_has(sgx_audit::validate_snapshot(snapshot),
                   ErrorCode::TcsOffsetOutsideEnclave,
                   "TCS OENTRY outside fence");
    }
    {
        Snapshot snapshot = make_legal_enclave();
        snapshot.tcs[0].oentry = 0xFFFFFFFFFFFFFFFFULL;
        expect_has(sgx_audit::validate_snapshot(snapshot),
                   ErrorCode::TcsAddressOverflow,
                   "TCS OENTRY address overflow");
    }
    {
        Snapshot snapshot = make_legal_enclave();
        EpcmPage* tcs = find_page(snapshot, kBase + 0x1000ULL);
        CHECK(tcs != nullptr);
        if (tcs != nullptr) {
            tcs->valid = false;
        }
        expect_has(sgx_audit::validate_snapshot(snapshot),
                   ErrorCode::TcsPageNotFound, "missing TCS page");
    }
    {
        Snapshot snapshot = make_legal_enclave();
        snapshot.tcs[0].nssa = 0U;
        expect_has(sgx_audit::validate_snapshot(snapshot),
                   ErrorCode::TcsInvalidNssa, "TCS NSSA zero");
    }
}

}  // namespace

int main() {
    test_legal_snapshot();
    test_legal_edmm_replay();
    test_legal_emodt_remove_lifecycle();
    test_epcm_invariants();
    test_secs_layout();
    test_edmm_rejections();
    test_tcs_closure();

    if (g_failures != 0) {
        std::cerr << g_failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all SGX EPCM audit tests passed\n";
    return 0;
}
