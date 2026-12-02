// Unit tests for gsb::chained_audit. All Mach-O samples are synthesized in
// memory by tests/macho_fixture.hpp; no external files or dependencies.

#include "gsb/chained_fixups_audit.hpp"
#include "macho_fixture.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

using namespace gsb::chained_audit;
using namespace gsb::chained_audit::test;

namespace {

int g_checks = 0;
int g_failures = 0;

struct TestRegistry {
    std::vector<std::pair<std::string, void (*)()>> tests;
};

TestRegistry& registry() {
    static TestRegistry reg;
    return reg;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) { registry().tests.emplace_back(name, fn); }
};

#define TEST_CASE(name)                                                                          \
    static void name();                                                                         \
    static Registrar registrar_##name(#name, name);                                             \
    static void name()

#define CHECK(cond)                                                                              \
    do {                                                                                        \
        ++g_checks;                                                                             \
        if (!(cond)) {                                                                          \
            ++g_failures;                                                                       \
            std::fprintf(stderr, "  CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
        }                                                                                       \
    } while (0)

#define CHECK_EQ(a, b)                                                                           \
    do {                                                                                        \
        auto check_va_ = (a);                                                                   \
        auto check_vb_ = (b);                                                                   \
        ++g_checks;                                                                             \
        if (!(check_va_ == check_vb_)) {                                                        \
            ++g_failures;                                                                       \
            std::fprintf(stderr, "  CHECK_EQ failed %s:%d: %s == %s (%lld vs %lld)\n",         \
                         __FILE__, __LINE__, #a, #b,                                           \
                         static_cast<long long>(check_va_),                                    \
                         static_cast<long long>(check_vb_));                                    \
        }                                                                                       \
    } while (0)

AuditReport auditFixture(const BuiltFixture& fx, AuditOptions options = AuditOptions{}) {
    return auditMachO(fx.data.data(), fx.data.size(), options);
}

std::vector<SegSpec> x86Segments() {
    return {
        {"__PAGEZERO", 0x0ull, 0x100000000ull, 0x0ull, 0x0ull, 0u, 0u},
        {"__TEXT", 0x100000000ull, 0x1000ull, 0x0ull, 0x1000ull, 7u, 5u},
        {"__DATA_CONST", 0x100001000ull, 0x1000ull, 0x1000ull, 0x1000ull, 7u, 3u},
        {"__LINKEDIT", 0x100002000ull, 0x1000ull, 0x2000ull, 0x1000ull, 7u, 1u},
    };
}

std::vector<SegSpec> arm64eSegments() {
    return {
        {"__PAGEZERO", 0x0ull, 0x100000000ull, 0x0ull, 0x0ull, 0u, 0u},
        {"__TEXT", 0x100000000ull, 0x8000ull, 0x0ull, 0x8000ull, 7u, 5u},
        {"__DATA_CONST", 0x100008000ull, 0x4000ull, 0x8000ull, 0x4000ull, 7u, 3u},
        {"__LINKEDIT", 0x100010000ull, 0x4000ull, 0xc000ull, 0x1000ull, 7u, 1u},
    };
}

FixtureSpec baseX86Spec() {
    FixtureSpec spec;
    spec.cputype = static_cast<uint32_t>(kCpuTypeX8664);
    spec.cpusubtype = 3;
    spec.segs = x86Segments();
    spec.blobOff = 0x2000;
    spec.importsFormat = 1;
    spec.imports = {ImportSpec{1, false, "_malloc"}, ImportSpec{2, false, "_free"},
                    ImportSpec{2, false, "_printf"}};
    return spec;
}

FixtureSpec baseArm64eSpec() {
    FixtureSpec spec;
    spec.cputype = static_cast<uint32_t>(kCpuTypeArm64);
    spec.cpusubtype = 0x80000002u;
    spec.segs = arm64eSegments();
    spec.blobOff = 0xc000;
    spec.importsFormat = 1;
    spec.imports = {ImportSpec{1, false, "_foo"}, ImportSpec{2, false, "_bar"}};
    return spec;
}

} // namespace

// ---------------------------------------------------------------------------
// Required coverage: legal X86_64 (DYLD_CHAINED_PTR_64_OFFSET, 4K pages,
// 12-bit next x4) fixup chain with binds and an image-relative rebase.
// ---------------------------------------------------------------------------
TEST_CASE(test_valid_x86_64_ptr64_offset_chain) {
    FixtureSpec spec = baseX86Spec();
    PageSpec page;
    page.segIndex = 2;
    page.pageSize = kPageSize4K;
    page.pointerFormat = 6; // current SDK DYLD_CHAINED_PTR_64_OFFSET
    page.pageStarts = {0x100};
    page.slots = {
        {0x100, p64Bind(0, 2)},
        {0x108, p64Bind(1, 2)},
        {0x110, p64Rebase(0x0F00, 2)}, // offset -> 0x100000F00 in __TEXT
        {0x118, p64Bind(2, 0)},
    };
    spec.pages = {page};

    BuiltFixture fx = buildFixture(spec);
    AuditReport report = auditFixture(fx);

    CHECK(!report.hasErrors());
    if (report.hasErrors()) {
        for (const Issue& issue : report.issues) {
            std::fprintf(stderr, "  unexpected %s: %s\n", issueCodeName(issue.code),
                         issue.message.c_str());
        }
    }
    CHECK(report.validThinMachO64);
    CHECK(report.hasChainedFixups);
    CHECK_EQ(report.imports.size(), 3u);
    CHECK(report.imports[0].name == "_malloc");
    CHECK(report.imports[1].libOrdinal == 2);
    CHECK(report.imports[2].name == "_printf");

    CHECK_EQ(report.chains.size(), 1u);
    const ChainPageResult& chain = report.chains[0];
    CHECK(chain.family == PtrFormatFamily::kPtr64Offset);
    CHECK_EQ(chain.entriesDecoded, 4u);
    CHECK(chain.terminatedByNextZero);
    CHECK(chain.firstSlotFileOffset == 0x1100ull);
    CHECK(chain.firstSlotVmAddress == 0x100001100ull);

    CHECK(chain.entries[0].bind);
    CHECK(chain.entries[0].ordinal == 0);
    CHECK(chain.entries[0].next == 2);
    CHECK(chain.entries[0].strideBytes == 4);
    CHECK(chain.entries[1].ordinal == 1);
    CHECK(!chain.entries[2].bind);
    CHECK(chain.entries[2].targetVmAddress == 0x100000F00ull);
    CHECK(chain.entries[2].targetInMappedSegment);
    CHECK(chain.entries[3].bind);
    CHECK(chain.entries[3].ordinal == 2);
    CHECK(chain.entries[3].next == 0);
}

// The same 64-bit layout in full-VM (DYLD_CHAINED_PTR_64) numbering, both
// the historical raw value 0 and the current SDK raw value 2.
TEST_CASE(test_valid_x86_64_ptr64_vm_numbering) {
    for (uint16_t rawFormat : {0u, 2u}) {
        FixtureSpec spec = baseX86Spec();
        PageSpec page;
        page.segIndex = 2;
        page.pageSize = kPageSize4K;
        page.pointerFormat = static_cast<uint16_t>(rawFormat);
        page.pageStarts = {0x100};
        page.slots = {
            {0x100, p64Bind(0, 2)},
            {0x108, p64Rebase(0x100000F00ULL, 2)}, // full VM address
            {0x110, p64Bind(1, 0)},
        };
        spec.pages = {page};
        BuiltFixture fx = buildFixture(spec);
        AuditReport report = auditFixture(fx);
        CHECK(!report.hasErrors());
        CHECK_EQ(report.chains.size(), 1u);
        if (report.chains.size() == 1) {
            const ChainPageResult& chain = report.chains[0];
            CHECK(chain.family == PtrFormatFamily::kPtr64Vm);
            CHECK(chain.entries.size() == 3);
            if (chain.entries.size() == 3) {
                CHECK(chain.entries[1].targetVmAddress == 0x100000F00ull);
                CHECK(chain.entries[1].targetInMappedSegment);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Required coverage: legal ARM64E chain (16 KiB pages, 11-bit next x8,
// 43+8 target decode, 19-bit signed bind addend), current raw value 1 and
// historical raw value 5.
// ---------------------------------------------------------------------------
TEST_CASE(test_valid_arm64e_chain) {
    for (uint16_t rawFormat : {1u, 5u}) {
        FixtureSpec spec = baseArm64eSpec();
        PageSpec page;
        page.segIndex = 2;
        page.pageSize = kPageSize16K;
        page.pointerFormat = rawFormat;
        page.pageStarts = {0x0};
        page.slots = {
            {0x00, armBind(0, 1)},
            {0x08, armRebaseVm(0x100004A73ULL, 1)},
            {0x10, armBind(1, 1, 5)},
            {0x18, armRebaseVm(0x100008100ULL, 0)},
        };
        spec.pages = {page};
        BuiltFixture fx = buildFixture(spec);
        AuditReport report = auditFixture(fx);
        CHECK(!report.hasErrors());
        if (report.hasErrors()) {
            for (const Issue& issue : report.issues) {
                std::fprintf(stderr, "  unexpected %s: %s\n", issueCodeName(issue.code),
                             issue.message.c_str());
            }
        }
        CHECK_EQ(report.imports.size(), 2u);
        CHECK_EQ(report.chains.size(), 1u);
        if (report.chains.size() != 1) continue;
        const ChainPageResult& chain = report.chains[0];
        CHECK(chain.family == PtrFormatFamily::kArm64e);
        CHECK_EQ(chain.entriesDecoded, 4u);
        CHECK(chain.firstSlotFileOffset == 0x8000ull);
        CHECK(chain.firstSlotVmAddress == 0x100008000ull);
        CHECK(chain.entries[0].bind && chain.entries[0].ordinal == 0 &&
              chain.entries[0].next == 1 && chain.entries[0].strideBytes == 8);
        CHECK(!chain.entries[1].bind);
        CHECK(chain.entries[1].targetVmAddress == 0x100004A73ull);
        CHECK(chain.entries[1].targetInMappedSegment);
        CHECK(chain.entries[2].bind);
        CHECK(chain.entries[2].ordinal == 1);
        CHECK(chain.entries[2].addend == 5);
        CHECK(!chain.entries[3].bind);
        CHECK(chain.entries[3].targetVmAddress == 0x100008100ull);
        CHECK(chain.entries[3].targetInMappedSegment);
    }
}

// PAC-authenticated ARM64E entries (auth_rebase runtime offset + auth_bind)
// must decode to in-range targets and PAC metadata.
TEST_CASE(test_arm64e_authenticated_entries) {
    FixtureSpec spec = baseArm64eSpec();
    spec.imports = {ImportSpec{1, false, "_CFRelease"}};
    PageSpec page;
    page.segIndex = 2;
    page.pageSize = kPageSize16K;
    page.pointerFormat = 1;
    page.pageStarts = {0x0};
    page.slots = {
        {0x00, armAuthRebaseOffset(0x2AA8, 1, 0xD804, 0, true)},
        {0x08, armAuthBind(0, 0, 0, 0, true)},
    };
    spec.pages = {page};
    BuiltFixture fx = buildFixture(spec);
    AuditReport report = auditFixture(fx);
    CHECK(!report.hasErrors());
    if (report.hasErrors()) {
        for (const Issue& issue : report.issues) {
            std::fprintf(stderr, "  unexpected %s: %s\n", issueCodeName(issue.code),
                         issue.message.c_str());
        }
    }
    CHECK_EQ(report.chains.size(), 1u);
    if (report.chains.size() == 1 && report.chains[0].entries.size() == 2) {
        const ChainEntryInfo& rebase = report.chains[0].entries[0];
        CHECK(rebase.auth);
        CHECK(!rebase.bind);
        CHECK(rebase.diversity == 0xD804);
        CHECK(rebase.addressDiversified);
        CHECK(rebase.targetVmAddress == 0x100002AA8ull);
        CHECK(rebase.targetInMappedSegment);
        const ChainEntryInfo& bind = report.chains[0].entries[1];
        CHECK(bind.auth && bind.bind);
        CHECK(bind.ordinal == 0);
        CHECK(bind.addressDiversified);
    }
}

// ---------------------------------------------------------------------------
// Required attack coverage: bind ordinal beyond imports_count.
// ---------------------------------------------------------------------------
TEST_CASE(test_bind_ordinal_out_of_range) {
    FixtureSpec spec = baseX86Spec(); // imports_count == 3
    PageSpec page;
    page.segIndex = 2;
    page.pageSize = kPageSize4K;
    page.pointerFormat = 6;
    page.pageStarts = {0x100};
    page.slots = {
        {0x100, p64Bind(99, 2)}, // ordinal 99 >= 3
        {0x108, p64Bind(1, 0)},
    };
    spec.pages = {page};
    BuiltFixture fx = buildFixture(spec);
    AuditReport report = auditFixture(fx);

    const Issue* issue = report.findFirst(IssueCode::kBindOrdinalOutOfRange);
    CHECK(issue != nullptr);
    if (issue) {
        CHECK(issue->detail == 99);
        CHECK(issue->segmentName == "__DATA_CONST");
        CHECK(issue->slotFileOffset == 0x1100ull);
    }
    CHECK_EQ(report.chains.size(), 1u); // walk continues after semantic error
    CHECK(report.hasIssue(IssueCode::kBindOrdinalOutOfRange));
}

// ---------------------------------------------------------------------------
// Required attack coverage: next stride crosses the page boundary.
// x86_64 layout: 12-bit next in 4-byte units; arm64e: 11-bit next in 8 units.
// ---------------------------------------------------------------------------
TEST_CASE(test_next_step_leaves_page_x86_64) {
    FixtureSpec spec = baseX86Spec();
    spec.imports = {ImportSpec{1, false, "_sym"}};
    PageSpec page;
    page.segIndex = 2;
    page.pageSize = kPageSize4K;
    page.pointerFormat = 6;
    page.pageStarts = {0x0F00}; // first slot near end of the 4 KiB page
    page.slots = {{0x0F00, p64Rebase(0x100, 256)}}; // 256*4 = 0x400 -> off page
    spec.pages = {page};
    BuiltFixture fx = buildFixture(spec);
    AuditReport report = auditFixture(fx);

    const Issue* issue = report.findFirst(IssueCode::kNextStepLeavesPage);
    CHECK(issue != nullptr);
    if (issue) CHECK(issue->detail == 0x2300ull); // 0x1F00 + 0x400
    CHECK(!report.hasIssue(IssueCode::kChainEntryOutOfFile));
}

TEST_CASE(test_next_step_leaves_page_arm64e) {
    FixtureSpec spec = baseArm64eSpec();
    spec.imports = {ImportSpec{1, false, "_sym"}};
    PageSpec page;
    page.segIndex = 2;
    page.pageSize = kPageSize16K;
    page.pointerFormat = 1;
    page.pageStarts = {0x3F00}; // near end of the 16 KiB page
    page.slots = {{0x3F00, armRebaseVm(0x100004790ULL, 32)}}; // 32*8 = 0x100
    spec.pages = {page};
    BuiltFixture fx = buildFixture(spec);
    AuditReport report = auditFixture(fx);

    const Issue* issue = report.findFirst(IssueCode::kNextStepLeavesPage);
    CHECK(issue != nullptr);
    if (issue) CHECK(issue->detail == 0xC000ull); // page end
}

// Forged page_start offset outside the declared page size.
TEST_CASE(test_page_start_offset_out_of_page) {
    FixtureSpec spec = baseX86Spec();
    PageSpec page;
    page.segIndex = 2;
    page.pageSize = kPageSize4K;
    page.pointerFormat = 6;
    page.pageStarts = {0x1234};
    spec.pages = {page};
    BuiltFixture fx = buildFixture(spec);
    AuditReport report = auditFixture(fx);
    CHECK(report.hasIssue(IssueCode::kPageStartOffsetOutOfPage));
    CHECK_EQ(report.chains.size(), 0u);
}

// ---------------------------------------------------------------------------
// Required attack coverage: chain slot inside read-only __TEXT.
// ---------------------------------------------------------------------------
TEST_CASE(test_fixup_slot_in_text_segment) {
    FixtureSpec spec = baseX86Spec();
    spec.imports = {ImportSpec{1, false, "_sym"}};
    PageSpec page;
    page.segIndex = 1; // __TEXT
    page.pageSize = kPageSize4K;
    page.pointerFormat = 6;
    page.pageStarts = {0x800};
    page.slots = {{0x800, p64Bind(0, 0)}};
    spec.pages = {page};
    BuiltFixture fx = buildFixture(spec);
    AuditReport report = auditFixture(fx);

    const Issue* issue = report.findFirst(IssueCode::kFixupSlotInTextSegment);
    CHECK(issue != nullptr);
    if (issue) {
        CHECK(issue->segmentName == "__TEXT");
        CHECK(issue->slotFileOffset == 0x800ull);
        CHECK(issue->slotVmAddress == 0x100000800ull);
    }
}

// A rebase *target* legitimately pointing into __TEXT must NOT be flagged:
// the illegal-write control concerns the chain slot (write destination),
// while rebase targets are pointer values and commonly reference __TEXT.
TEST_CASE(test_rebase_target_in_text_is_legal) {
    FixtureSpec spec = baseX86Spec();
    PageSpec page;
    page.segIndex = 2;
    page.pageSize = kPageSize4K;
    page.pointerFormat = 6;
    page.pageStarts = {0x100};
    page.slots = {{0x100, p64Rebase(0x0F00, 0)}}; // target 0x100000F00 in __TEXT
    spec.pages = {page};
    BuiltFixture fx = buildFixture(spec);
    AuditReport report = auditFixture(fx);
    CHECK(!report.hasIssue(IssueCode::kRebaseTargetOutsideSegments));
    CHECK(!report.hasIssue(IssueCode::kFixupSlotInTextSegment));
}

// ---------------------------------------------------------------------------
// Required attack coverage: truncated symbol string (no NUL inside blob).
// ---------------------------------------------------------------------------
TEST_CASE(test_symbol_string_truncation) {
    FixtureSpec spec = baseX86Spec();
    spec.imports = {ImportSpec{1, false, "_this_is_a_truncated_symbol_name", 0, true}};
    spec.pages.clear();
    BuiltFixture fx = buildFixture(spec);
    AuditReport report = auditFixture(fx);

    const Issue* issue = report.findFirst(IssueCode::kImportNameTruncated);
    CHECK(issue != nullptr);
    if (issue) CHECK(issue->detail == 1); // auto name offset after leading NUL
    CHECK_EQ(report.imports.size(), 1u);
    CHECK(report.imports[0].name.empty());
}

TEST_CASE(test_import_name_offset_out_of_range) {
    FixtureSpec spec = baseX86Spec();
    ImportSpec imp{1, false, "_far"};
    imp.useExplicitNameOffset = true;
    imp.explicitNameOffset = 0x700000;
    spec.imports = {imp};
    spec.pages.clear();
    BuiltFixture fx = buildFixture(spec);
    AuditReport report = auditFixture(fx);
    CHECK(report.hasIssue(IssueCode::kImportNameOffsetOutOfRange));
}

// ---------------------------------------------------------------------------
// All three import table formats decode their bitfields correctly.
// ---------------------------------------------------------------------------
TEST_CASE(test_import_formats_bitfield_decode) {
    {
        FixtureSpec spec = baseX86Spec();
        spec.importsFormat = kImportFormatDefault;
        spec.imports = {ImportSpec{0xF1, true, "_weak_ord"}}; // 8-bit lib ordinal
        spec.pages.clear();
        BuiltFixture fx = buildFixture(spec);
        AuditReport r = auditFixture(fx);
        CHECK(!r.hasErrors());
        CHECK_EQ(r.imports.size(), 1u);
        CHECK(r.imports[0].entrySize == 4);
        CHECK(r.imports[0].libOrdinal == 0xF1u);
        CHECK(r.imports[0].weakImport);
        CHECK(r.imports[0].name == "_weak_ord");
    }
    {
        FixtureSpec spec = baseX86Spec();
        spec.importsFormat = kImportFormatAddend;
        spec.imports = {ImportSpec{3, false, "_add_sym", -12345}};
        spec.pages.clear();
        BuiltFixture fx = buildFixture(spec);
        AuditReport r = auditFixture(fx);
        CHECK(!r.hasErrors());
        CHECK_EQ(r.imports.size(), 1u);
        CHECK(r.imports[0].entrySize == 8);
        CHECK(r.imports[0].hasAddend);
        CHECK(r.imports[0].addend == -12345);
        CHECK(r.imports[0].name == "_add_sym");
    }
    {
        FixtureSpec spec = baseX86Spec();
        spec.importsFormat = kImportFormatAddend64;
        spec.imports = {ImportSpec{0xFFF1, true, "_add64_sym", static_cast<int64_t>(-7)}};
        spec.pages.clear();
        BuiltFixture fx = buildFixture(spec);
        AuditReport r = auditFixture(fx);
        CHECK(!r.hasErrors());
        if (r.hasErrors()) {
            for (const Issue& issue : r.issues) {
                std::fprintf(stderr, "  fmt3 unexpected %s: %s\n", issueCodeName(issue.code),
                             issue.message.c_str());
            }
        }
        CHECK_EQ(r.imports.size(), 1u);
        CHECK(r.imports[0].entrySize == 16);
        CHECK(r.imports[0].libOrdinal == 0xFFF1u); // 16-bit ordinal field
        CHECK(r.imports[0].weakImport);
        CHECK(r.imports[0].name == "_add64_sym");
        CHECK(r.imports[0].hasAddend);
        CHECK(r.imports[0].addend == -7);
    }
}

// ---------------------------------------------------------------------------
// Blob / offset validation and overflow-safe total length handling.
// ---------------------------------------------------------------------------
TEST_CASE(test_fixups_blob_out_of_file) {
    FixtureSpec spec = baseX86Spec();
    PageSpec page;
    page.segIndex = 2;
    page.pageSize = kPageSize4K;
    page.pointerFormat = 6;
    page.pageStarts = {0x100};
    page.slots = {{0x100, p64Bind(0, 0)}};
    spec.pages = {page};
    BuiltFixture fx = buildFixture(spec);
    fxPut32(fx.data, fx.fixupsCmdFileOff + 12, 0xFFFFFFFFu); // datasize huge

    AuditReport r = auditFixture(fx);
    CHECK(r.hasIssue(IssueCode::kFixupsBlobOutOfFile));
}

TEST_CASE(test_internal_offset_out_of_blob) {
    FixtureSpec spec = baseX86Spec();
    PageSpec page;
    page.segIndex = 2;
    page.pageSize = kPageSize4K;
    page.pointerFormat = 6;
    page.pageStarts = {0x100};
    page.slots = {{0x100, p64Bind(0, 0)}};
    spec.pages = {page};
    BuiltFixture fx = buildFixture(spec);
    fxPut32(fx.data, fx.blobOff + 4, 0x0000FFFFu); // starts_offset beyond blob

    AuditReport r = auditFixture(fx);
    CHECK(r.hasIssue(IssueCode::kInternalOffsetOutOfBlob));
}

TEST_CASE(test_import_count_32bit_overflow_safe) {
    FixtureSpec spec = baseX86Spec();
    PageSpec page;
    page.segIndex = 2;
    page.pageSize = kPageSize4K;
    page.pointerFormat = 6;
    page.pageStarts = {0x100};
    page.slots = {
        {0x100, p64Bind(0, 2)},
        {0x108, p64Bind(1, 0)},
    };
    spec.pages = {page};
    BuiltFixture fx = buildFixture(spec);
    fxPut32(fx.data, fx.blobOff + 16, 0xFFFFFFFFu); // imports_count enormous

    AuditReport r = auditFixture(fx);
    CHECK(r.hasIssue(IssueCode::kOffsetOverflow32));
    CHECK(r.hasIssue(IssueCode::kImportTableTruncated));
    CHECK_EQ(r.imports.size(), 0u);
    CHECK_EQ(r.chains.size(), 1u); // chain walk still bounded and completed
}

TEST_CASE(test_bad_page_size_and_pointer_format) {
    {
        FixtureSpec spec = baseX86Spec();
        PageSpec page;
        page.segIndex = 2;
        page.pageSize = 0x2000; // 8 KiB, not allowed
        page.pointerFormat = 6;
        page.pageStarts = {0};
        spec.pages = {page};
        BuiltFixture fx = buildFixture(spec);
        AuditReport r = auditFixture(fx);
        CHECK(r.hasIssue(IssueCode::kBadPageSize));
    }
    {
        FixtureSpec spec = baseX86Spec();
        PageSpec page;
        page.segIndex = 2;
        page.pageSize = kPageSize4K;
        page.pointerFormat = 0xABCD;
        page.pageStarts = {0};
        spec.pages = {page};
        BuiltFixture fx = buildFixture(spec);
        AuditReport r = auditFixture(fx);
        CHECK(r.hasIssue(IssueCode::kUnsupportedPointerFormat));
    }
}

// A chain that exceeds the per-page step budget triggers the loop guard.
TEST_CASE(test_chain_step_limit_guard) {
    FixtureSpec spec = baseX86Spec();
    PageSpec page;
    page.segIndex = 2;
    page.pageSize = kPageSize4K;
    page.pointerFormat = 6;
    page.pageStarts = {0x100};
    page.slots = {
        {0x100, p64Bind(0, 2)},
        {0x108, p64Bind(1, 2)},
    };
    spec.pages = {page};
    BuiltFixture fx = buildFixture(spec);
    AuditOptions options;
    options.maxChainStepsPerPage = 1;
    AuditReport r = auditFixture(fx, options);
    CHECK(r.hasIssue(IssueCode::kChainStepLimitExceeded));
}

// Rebase target outside every mapped segment VM range.
TEST_CASE(test_rebase_target_outside_segments) {
    FixtureSpec spec = baseX86Spec();
    spec.imports = {ImportSpec{1, false, "_sym"}};
    PageSpec page;
    page.segIndex = 2;
    page.pageSize = kPageSize4K;
    page.pointerFormat = 6;
    page.pageStarts = {0x100};
    page.slots = {{0x100, p64Rebase(0x000999999ULL, 0)}}; // -> 0x100999999
    spec.pages = {page};
    BuiltFixture fx = buildFixture(spec);
    AuditReport r = auditFixture(fx);
    const Issue* issue = r.findFirst(IssueCode::kRebaseTargetOutsideSegments);
    CHECK(issue != nullptr);
    if (issue) CHECK(issue->detail == 0x100999999ull);
}

// A fat/universal buffer handed to the thin-image API is rejected clearly.
TEST_CASE(test_fat_buffer_rejected) {
    std::vector<uint8_t> fat(64, 0);
    fat[0] = 0xCA;
    fat[1] = 0xFE;
    fat[2] = 0xBA;
    fat[3] = 0xBE;
    AuditReport r = auditMachO(fat.data(), fat.size());
    CHECK(r.hasIssue(IssueCode::kFatBinaryUseAuditFile));
}

// Optional real-world smoke test: on a macOS host with /bin/ls present it must
// audit cleanly; elsewhere it skips. This guards decoder regressions against
// shipped ARM64E/X86_64 chained-fixup binaries.
TEST_CASE(test_real_system_binary_smoke) {
    std::ifstream probe("/bin/ls", std::ios::binary);
    if (!probe) {
        std::printf("  SKIP /bin/ls not available\n");
        return;
    }
    uint8_t magic[4] = {0, 0, 0, 0};
    probe.read(reinterpret_cast<char*>(magic), 4);
    const bool isMachO =
        (magic[0] == 0xFE && magic[1] == 0xED && magic[2] == 0xFA && magic[3] == 0xCF) ||
        (magic[0] == 0xCA && magic[1] == 0xFE && magic[2] == 0xBA && magic[3] == 0xBE) ||
        (magic[0] == 0xCA && magic[1] == 0xFE && magic[2] == 0xBA && magic[3] == 0xBF);
    if (!isMachO) {
        std::printf("  SKIP /bin/ls is not a Mach-O in this environment\n");
        return;
    }
    std::vector<AuditReport> reports = auditMachOFile("/bin/ls");
    CHECK(!reports.empty());
    for (const AuditReport& report : reports) {
        CHECK(!report.hasErrors());
        if (report.hasErrors()) {
            for (const Issue& issue : report.issues) {
                std::fprintf(stderr, "  real binary %s: %s: %s\n", report.source.c_str(),
                             issueCodeName(issue.code), issue.message.c_str());
            }
        }
    }
}

int main() {
    for (const auto& test : registry().tests) {
        const int before = g_failures;
        std::printf("[RUN ] %s\n", test.first.c_str());
        test.second();
        if (g_failures == before) {
            std::printf("[PASS] %s\n", test.first.c_str());
        } else {
            std::printf("[FAIL] %s (%d new failure(s))\n", test.first.c_str(),
                        g_failures - before);
        }
    }
    std::printf("\n%d check(s), %d failure(s) across %zu test(s)\n", g_checks, g_failures,
                registry().tests.size());
    return g_failures == 0 ? 0 : 1;
}
