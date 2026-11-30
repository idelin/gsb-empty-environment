#include "sgx_audit/epcm_audit.h"

#include <limits>
#include <map>
#include <utility>

namespace sgx_audit {

const char* to_string(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::SecsInvalidSize:
            return "SECS_INVALID_SIZE";
        case ErrorCode::SecsInvalidAlignment:
            return "SECS_INVALID_ALIGNMENT";
        case ErrorCode::SecsRangeOverflow:
            return "SECS_RANGE_OVERFLOW";
        case ErrorCode::DuplicateSecsId:
            return "DUPLICATE_SECS_ID";
        case ErrorCode::EpcmAddressMisaligned:
            return "EPCM_ADDRESS_MISALIGNED";
        case ErrorCode::InvalidPageType:
            return "EPCM_INVALID_PAGE_TYPE";
        case ErrorCode::UnknownEnclaveSecs:
            return "ENCLAVESECS_INVALID_REFERENCE";
        case ErrorCode::PageOutsideSecsFence:
            return "EPCM_PAGE_OUTSIDE_SECS_FENCE";
        case ErrorCode::EpcmDuplicateAddress:
            return "EPCM_DUPLICATE_ADDRESS";
        case ErrorCode::EpcmWriteWithoutRead:
            return "EPCM_WRITE_WITHOUT_READ";
        case ErrorCode::EpcmWxViolation:
            return "EPCM_WX_VIOLATION";
        case ErrorCode::SecsTcsPermissionsNonzero:
            return "EPCM_SECS_TCS_PERMISSIONS_NONZERO";
        case ErrorCode::PendingExecutablePage:
            return "EPCM_EXECUTABLE_PENDING_PAGE";
        case ErrorCode::InvalidEdmmOperation:
            return "EDMM_INVALID_OPERATION";
        case ErrorCode::EventAddressMisaligned:
            return "EDMM_ADDRESS_MISALIGNED";
        case ErrorCode::EventUnknownEnclave:
            return "EDMM_UNKNOWN_ENCLAVESECS";
        case ErrorCode::EventPageNotFound:
            return "EDMM_PAGE_NOT_FOUND";
        case ErrorCode::EaugRequiresInitializedEnclave:
            return "EAUG_REQUIRES_INITIALIZED_ENCLAVE";
        case ErrorCode::EaugOutsideEnclave:
            return "EAUG_ADDRESS_OUTSIDE_ENCLAVE";
        case ErrorCode::EaugAddressInUse:
            return "EAUG_ADDRESS_IN_USE";
        case ErrorCode::EaugInvalidPermissions:
            return "EAUG_INVALID_INITIAL_PERMISSIONS";
        case ErrorCode::EaugInvalidPageType:
            return "EAUG_INVALID_PAGE_TYPE";
        case ErrorCode::EmodprInvalidPageState:
            return "EMODPR_INVALID_PAGE_STATE";
        case ErrorCode::EmodprPrivilegeEscalation:
            return "EMODPR_PRIVILEGE_ESCALATION";
        case ErrorCode::MissingEblockBarrier:
            return "MISSING_EBLOCK_TLB_BARRIER";
        case ErrorCode::MissingEtrackTlbBarrier:
            return "MISSING_ETRACK_TLB_BARRIER";
        case ErrorCode::EacceptSecinfoMismatch:
            return "EACCEPT_SECINFO_MISMATCH";
        case ErrorCode::EacceptInvalidPageState:
            return "EACCEPT_INVALID_PAGE_STATE";
        case ErrorCode::EmodtInvalidPageState:
            return "EMODT_INVALID_PAGE_STATE";
        case ErrorCode::EmodtInvalidTargetType:
            return "EMODT_INVALID_TARGET_TYPE";
        case ErrorCode::PrematureEremoveViolation:
            return "PREMATURE_EREMOVE_VIOLATION";
        case ErrorCode::EremoveInvalidPageState:
            return "EREMOVE_INVALID_PAGE_STATE";
        case ErrorCode::UnacceptedPermissionChange:
            return "UNACCEPTED_PERMISSION_CHANGE";
        case ErrorCode::TcsPageNotFound:
            return "TCS_PAGE_NOT_FOUND";
        case ErrorCode::TcsInvalidNssa:
            return "TCS_INVALID_NSSA";
        case ErrorCode::TcsInvalidCssa:
            return "TCS_INVALID_CSSA";
        case ErrorCode::TcsAddressOverflow:
            return "TCS_ADDRESS_OVERFLOW";
        case ErrorCode::TcsOffsetOutsideEnclave:
            return "TCS_OFFSET_OUTSIDE_ENCLAVE";
        case ErrorCode::DuplicateTcsConfig:
            return "DUPLICATE_TCS_CONFIG";
        case ErrorCode::TcsInvalidEntryPage:
            return "TCS_INVALID_ENTRY_PAGE";
        case ErrorCode::TcsInvalidSsaPage:
            return "TCS_INVALID_SSA_PAGE";
        case ErrorCode::InvalidSsaFrameSize:
            return "INVALID_SSA_FRAME_SIZE";
        case ErrorCode::DanglingModifiedPage:
            return "EMODT_DANGLING_MODIFIED_PAGE";
    }
    return "UNKNOWN_ERROR";
}

void AuditReport::add(Diagnostic diagnostic) {
    diagnostics_.push_back(std::move(diagnostic));
}

bool AuditReport::contains(ErrorCode code) const noexcept {
    for (const auto& diagnostic : diagnostics_) {
        if (diagnostic.code == code) {
            return true;
        }
    }
    return false;
}

namespace {

constexpr std::uint64_t kMaxU64 = std::numeric_limits<std::uint64_t>::max();

struct PageKey {
    std::uint64_t enclave_secs{};
    std::uint64_t address{};

    bool operator<(const PageKey& other) const noexcept {
        if (enclave_secs != other.enclave_secs) {
            return enclave_secs < other.enclave_secs;
        }
        return address < other.address;
    }
};

bool is_power_of_two(std::uint64_t value) noexcept {
    return value != 0U && (value & (value - 1U)) == 0U;
}

bool secs_has_valid_layout(const Secs& secs) noexcept {
    if (secs.size < kPageSize || !is_power_of_two(secs.size)) {
        return false;
    }
    if (secs.base_addr % secs.size != 0U) {
        return false;
    }
    return secs.base_addr <= kMaxU64 - secs.size;
}

bool page_inside_fence(const Secs& secs, std::uint64_t address) noexcept {
    if (!secs_has_valid_layout(secs)) {
        return false;
    }
    if (address < secs.base_addr) {
        return false;
    }
    const std::uint64_t offset = address - secs.base_addr;
    if (offset >= secs.size) {
        return false;
    }

    const std::uint64_t page_mask = kPageSize - 1U;
    const std::uint64_t page_start = address & ~page_mask;
    if (page_start < secs.base_addr) {
        return false;
    }
    const std::uint64_t page_offset = page_start - secs.base_addr;
    return page_offset <= secs.size - kPageSize;
}

bool range_pages_inside_fence(const Secs& secs,
                              std::uint64_t start,
                              std::uint64_t length) noexcept {
    if (!secs_has_valid_layout(secs) || length == 0U || length > secs.size) {
        return false;
    }
    if (start < secs.base_addr) {
        return false;
    }
    const std::uint64_t offset = start - secs.base_addr;
    if (offset > secs.size - length) {
        return false;
    }

    const std::uint64_t page_mask = kPageSize - 1U;
    const std::uint64_t last = start + length - 1U;
    const std::uint64_t first_page = start & ~page_mask;
    const std::uint64_t last_page = last & ~page_mask;
    if (first_page < secs.base_addr) {
        return false;
    }
    const std::uint64_t last_offset = last_page - secs.base_addr;
    return last_offset <= secs.size - kPageSize;
}

bool is_page_type_valid(PageType type) noexcept {
    const unsigned raw = static_cast<unsigned>(type);
    return raw <= static_cast<unsigned>(PageType::SsRest);
}

bool requires_linear_fence(PageType type) noexcept {
    return type == PageType::Reg || type == PageType::Tcs ||
           type == PageType::Trim;
}

void add_diagnostic(AuditReport& report,
                    ErrorCode code,
                    std::uint64_t enclave_secs,
                    std::uint64_t address,
                    std::string detail) {
    Diagnostic diagnostic;
    diagnostic.code = code;
    diagnostic.enclave_secs = enclave_secs;
    diagnostic.address = address;
    diagnostic.detail = std::move(detail);
    report.add(std::move(diagnostic));
}

void add_event_diagnostic(AuditReport& report,
                          ErrorCode code,
                          const EdmmEvent& event,
                          std::size_t event_index,
                          std::string detail) {
    Diagnostic diagnostic;
    diagnostic.code = code;
    diagnostic.enclave_secs = event.enclave_secs;
    diagnostic.address = event.address;
    diagnostic.detail = std::move(detail);
    diagnostic.event_scoped = true;
    diagnostic.event_index = event_index;
    report.add(std::move(diagnostic));
}

struct AnalysisContext {
    const Snapshot& snapshot;
    const AuditPolicy& policy;
    AuditReport& report;
    std::map<std::uint64_t, std::size_t> secs_by_id;
    std::map<PageKey, std::size_t> valid_pages;
    std::map<PageKey, std::size_t> tcs_seen;
};

void analyze_secs(AnalysisContext& context) {
    for (std::size_t index = 0; index < context.snapshot.secs.size(); ++index) {
        const Secs& secs = context.snapshot.secs[index];
        if (secs.size < kPageSize || !is_power_of_two(secs.size)) {
            add_diagnostic(context.report, ErrorCode::SecsInvalidSize,
                           secs.enclave_secs, 0U,
                           "SECS size must be a power of two and at least 4096");
        } else if (secs.base_addr % secs.size != 0U) {
            add_diagnostic(context.report, ErrorCode::SecsInvalidAlignment,
                           secs.enclave_secs, secs.base_addr,
                           "SECS base address is not naturally aligned to size");
        }
        if (secs.base_addr > kMaxU64 - secs.size) {
            add_diagnostic(context.report, ErrorCode::SecsRangeOverflow,
                           secs.enclave_secs, secs.base_addr,
                           "SECS base address plus size overflows 64 bits");
        }

        const auto inserted =
            context.secs_by_id.emplace(secs.enclave_secs, index);
        if (!inserted.second) {
            add_diagnostic(context.report, ErrorCode::DuplicateSecsId,
                           secs.enclave_secs, 0U,
                           "multiple SECS records use the same ENCLAVESECS id");
        }
    }
}

void analyze_pages(AnalysisContext& context) {
    context.valid_pages.clear();

    for (std::size_t index = 0; index < context.snapshot.pages.size(); ++index) {
        const EpcmPage& page = context.snapshot.pages[index];
        if (page.address % kPageSize != 0U) {
            add_diagnostic(context.report, ErrorCode::EpcmAddressMisaligned,
                           page.enclave_secs, page.address,
                           "EPCM ADDRESS is not 4 KiB aligned");
        }

        if (!is_page_type_valid(page.pt)) {
            add_diagnostic(context.report, ErrorCode::InvalidPageType,
                           page.enclave_secs, page.address,
                           "EPCM PT value is outside PT_SECS..PT_SS_REST");
            continue;
        }

        if (page.w && !page.r) {
            add_diagnostic(context.report, ErrorCode::EpcmWriteWithoutRead,
                           page.enclave_secs, page.address,
                           "EPCM page has W=1 while R=0");
        }
        if (context.policy.strict_wx && page.pt == PageType::Reg && page.w &&
            page.x) {
            add_diagnostic(context.report, ErrorCode::EpcmWxViolation,
                           page.enclave_secs, page.address,
                           "strict W^X policy rejects PT_REG with W=1 and X=1");
        }
        if ((page.pt == PageType::Secs || page.pt == PageType::Tcs) &&
            (page.r || page.w || page.x)) {
            add_diagnostic(context.report,
                           ErrorCode::SecsTcsPermissionsNonzero,
                           page.enclave_secs, page.address,
                           "PT_SECS and PT_TCS entries must have R/W/X all zero");
        }
        if (page.valid && page.pt == PageType::Reg && page.pending &&
            page.x) {
            add_diagnostic(context.report, ErrorCode::PendingExecutablePage,
                           page.enclave_secs, page.address,
                           "a PENDING page cannot be executable before EACCEPT");
        }

        if (!page.valid) {
            continue;
        }

        const auto secs_it = context.secs_by_id.find(page.enclave_secs);
        if (secs_it == context.secs_by_id.end()) {
            add_diagnostic(context.report, ErrorCode::UnknownEnclaveSecs,
                           page.enclave_secs, page.address,
                           "valid EPCM page references an unknown ENCLAVESECS");
            continue;
        }

        const Secs& secs = context.snapshot.secs[secs_it->second];
        if (requires_linear_fence(page.pt) &&
            !page_inside_fence(secs, page.address)) {
            add_diagnostic(context.report, ErrorCode::PageOutsideSecsFence,
                           page.enclave_secs, page.address,
                           "valid page is not fully covered by the SECS fence");
        }

        const PageKey key{page.enclave_secs, page.address};
        const auto inserted = context.valid_pages.emplace(key, index);
        if (!inserted.second) {
            add_diagnostic(context.report,
                           ErrorCode::EpcmDuplicateAddress,
                           page.enclave_secs, page.address,
                           "two valid physical EPCM pages map to one linear address");
        }
    }
}

void check_offset_page(AnalysisContext& context,
                       const Secs& secs,
                       std::uint64_t offset,
                       const char* offset_name) {
    if (!secs_has_valid_layout(secs)) {
        return;
    }
    if (secs.base_addr > kMaxU64 - offset) {
        add_diagnostic(context.report, ErrorCode::TcsAddressOverflow,
                       secs.enclave_secs, secs.base_addr,
                       std::string("SECS.BASEADDR + ") + offset_name +
                           " overflows 64 bits");
        return;
    }
    const std::uint64_t target = secs.base_addr + offset;
    if (!page_inside_fence(secs, target)) {
        add_diagnostic(context.report, ErrorCode::TcsOffsetOutsideEnclave,
                       secs.enclave_secs, target,
                       std::string(offset_name) +
                           " does not cover a page strictly inside the SECS fence");
    }
}

void analyze_tcs_structure(AnalysisContext& context) {
    for (const TcsConfig& tcs : context.snapshot.tcs) {
        const auto secs_it = context.secs_by_id.find(tcs.enclave_secs);
        if (secs_it == context.secs_by_id.end()) {
            add_diagnostic(context.report, ErrorCode::UnknownEnclaveSecs,
                           tcs.enclave_secs, tcs.address,
                           "TCS config references an unknown ENCLAVESECS");
            continue;
        }

        const PageKey key{tcs.enclave_secs, tcs.address};
        const auto inserted = context.tcs_seen.emplace(key, 0U);
        if (!inserted.second) {
            add_diagnostic(context.report, ErrorCode::DuplicateTcsConfig,
                           tcs.enclave_secs, tcs.address,
                           "multiple TCS configs describe the same TCS page");
        }

        if (tcs.nssa == 0U) {
            add_diagnostic(context.report, ErrorCode::TcsInvalidNssa,
                           tcs.enclave_secs, tcs.address,
                           "TCS NSSA must be at least 1");
        }
        if (tcs.cssa >= tcs.nssa) {
            add_diagnostic(context.report, ErrorCode::TcsInvalidCssa,
                           tcs.enclave_secs, tcs.address,
                           "TCS CSSA must be less than NSSA");
        }

        const Secs& secs = context.snapshot.secs[secs_it->second];
        check_offset_page(context, secs, tcs.oentry, "OENTRY");
        check_offset_page(context, secs, tcs.ossa, "OSSA");
        check_offset_page(context, secs, tcs.ofsbase, "OFSBASE");
        check_offset_page(context, secs, tcs.ogsbase, "OGSBASE");

        if (context.policy.ssa_frame_size < kPageSize ||
            context.policy.ssa_frame_size % kPageSize != 0U) {
            add_diagnostic(context.report, ErrorCode::InvalidSsaFrameSize,
                           tcs.enclave_secs, tcs.address,
                           "ssa_frame_size must be a multiple of 4096");
            continue;
        }
        if (tcs.nssa == 0U || !secs_has_valid_layout(secs)) {
            continue;
        }

        const std::uint64_t frame_size = context.policy.ssa_frame_size;
        const std::uint64_t frame_count = static_cast<std::uint64_t>(tcs.nssa);
        if (frame_count > kMaxU64 / frame_size) {
            add_diagnostic(context.report, ErrorCode::TcsAddressOverflow,
                           tcs.enclave_secs, tcs.address,
                           "NSSA multiplied by the SSA frame size overflows");
            continue;
        }
        const std::uint64_t total_ssa_bytes = frame_count * frame_size;
        if (tcs.ossa > kMaxU64 - total_ssa_bytes ||
            secs.base_addr > kMaxU64 - (tcs.ossa + total_ssa_bytes)) {
            add_diagnostic(context.report, ErrorCode::TcsAddressOverflow,
                           tcs.enclave_secs, tcs.address,
                           "OSSA plus NSSA frames overflows 64 bits");
            continue;
        }

        const std::uint64_t ssa_start = secs.base_addr + tcs.ossa;
        if (!range_pages_inside_fence(secs, ssa_start, total_ssa_bytes)) {
            add_diagnostic(context.report,
                           ErrorCode::TcsOffsetOutsideEnclave,
                           tcs.enclave_secs, ssa_start,
                           "the complete OSSA/NSSA frame area is not inside the SECS fence");
        }
    }
}

bool valid_entry_page(const EpcmPage& page) noexcept {
    return page.valid && page.pt == PageType::Reg && page.x && !page.w &&
           !page.pending && !page.modified && !page.blocked && !page.pr;
}

bool valid_ssa_page(const EpcmPage& page) noexcept {
    return page.valid && page.pt == PageType::Reg && page.r && page.w &&
           !page.x && !page.pending;
}

const EpcmPage* find_valid_page(const AnalysisContext& context,
                                std::uint64_t enclave_secs,
                                std::uint64_t address) noexcept {
    const auto page_it =
        context.valid_pages.find(PageKey{enclave_secs, address});
    if (page_it == context.valid_pages.end()) {
        return nullptr;
    }
    return &context.snapshot.pages[page_it->second];
}

void analyze_tcs_final(AnalysisContext& context) {
    for (const TcsConfig& tcs : context.snapshot.tcs) {
        const auto secs_it = context.secs_by_id.find(tcs.enclave_secs);
        if (secs_it == context.secs_by_id.end()) {
            continue;
        }

        const EpcmPage* tcs_page =
            find_valid_page(context, tcs.enclave_secs, tcs.address);
        if (tcs_page == nullptr || tcs_page->pt != PageType::Tcs) {
            add_diagnostic(context.report, ErrorCode::TcsPageNotFound,
                           tcs.enclave_secs, tcs.address,
                           "TCS config does not reference a valid PT_TCS page");
        }

        const Secs& secs = context.snapshot.secs[secs_it->second];
        if (secs_has_valid_layout(secs) &&
            secs.base_addr <= kMaxU64 - tcs.oentry) {
            const std::uint64_t entry_address = secs.base_addr + tcs.oentry;
            const std::uint64_t page_mask = kPageSize - 1U;
            const std::uint64_t entry_page_address =
                entry_address & ~page_mask;
            const EpcmPage* entry =
                find_valid_page(context, tcs.enclave_secs,
                                entry_page_address);
            if (entry == nullptr || !valid_entry_page(*entry)) {
                add_diagnostic(context.report,
                               ErrorCode::TcsInvalidEntryPage,
                               tcs.enclave_secs, entry_page_address,
                               "TCS OENTRY must target a valid, executable, non-writable, accepted PT_REG page");
            }
        }

        if (context.policy.ssa_frame_size < kPageSize ||
            context.policy.ssa_frame_size % kPageSize != 0U ||
            tcs.nssa == 0U || !secs_has_valid_layout(secs)) {
            continue;
        }

        const std::uint64_t frame_size = context.policy.ssa_frame_size;
        for (std::uint32_t frame = 0U; frame < tcs.nssa; ++frame) {
            const std::uint64_t frame_index =
                static_cast<std::uint64_t>(frame);
            if (frame_index > kMaxU64 / frame_size) {
                break;
            }
            const std::uint64_t frame_delta = frame_index * frame_size;
            if (tcs.ossa > kMaxU64 - frame_delta) {
                break;
            }
            const std::uint64_t frame_offset = tcs.ossa + frame_delta;
            if (secs.base_addr > kMaxU64 - frame_offset) {
                break;
            }

            const std::uint64_t frame_start = secs.base_addr + frame_offset;
            if (frame_start > kMaxU64 - (frame_size - 1U)) {
                break;
            }
            const std::uint64_t frame_end = frame_start + frame_size - 1U;
            const std::uint64_t page_mask = kPageSize - 1U;
            const std::uint64_t first_page = frame_start & ~page_mask;
            const std::uint64_t last_page = frame_end & ~page_mask;
            bool frame_valid = true;
            for (std::uint64_t page_address = first_page;;) {
                const EpcmPage* ssa_page =
                    find_valid_page(context, tcs.enclave_secs,
                                    page_address);
                if (ssa_page == nullptr || !valid_ssa_page(*ssa_page)) {
                    frame_valid = false;
                    break;
                }
                if (page_address == last_page) {
                    break;
                }
                if (page_address > kMaxU64 - kPageSize) {
                    frame_valid = false;
                    break;
                }
                page_address += kPageSize;
            }
            if (!frame_valid) {
                add_diagnostic(context.report,
                               ErrorCode::TcsInvalidSsaPage,
                               tcs.enclave_secs, frame_start,
                               "every SSA frame page must be PT_REG R=1 W=1 X=0 and not PENDING");
            }
        }
    }
}

void analyze_steady_state(AnalysisContext& context) {
    if (!context.policy.require_steady_state) {
        return;
    }
    for (const EpcmPage& page : context.snapshot.pages) {
        if (!page.valid) {
            continue;
        }
        if (page.pr) {
            add_diagnostic(context.report,
                           ErrorCode::UnacceptedPermissionChange,
                           page.enclave_secs, page.address,
                           "EMODPR permission change remains unaccepted (PR=1)");
        }
        if (page.modified) {
            add_diagnostic(context.report,
                           ErrorCode::DanglingModifiedPage,
                           page.enclave_secs, page.address,
                           "EMODT page remains modified after the audit window");
        }
    }
}

struct RuntimePage {
    std::uint64_t block_epoch{0};
    bool tlb_tracked{false};
};

struct RuntimeEnclave {
    std::uint64_t etrack_epoch{0};
};

struct RuntimeState {
    std::map<PageKey, std::size_t> page_index;
    std::vector<RuntimePage> pages;
    std::map<std::uint64_t, std::size_t> secs_index;
    std::map<std::uint64_t, RuntimeEnclave> enclaves;
};

RuntimeState build_runtime_state(const Snapshot& snapshot) {
    RuntimeState runtime;
    for (std::size_t index = 0; index < snapshot.secs.size(); ++index) {
        const Secs& secs = snapshot.secs[index];
        runtime.secs_index.emplace(secs.enclave_secs, index);
        runtime.enclaves.emplace(secs.enclave_secs, RuntimeEnclave{});
    }
    runtime.pages.resize(snapshot.pages.size());
    for (std::size_t index = 0; index < snapshot.pages.size(); ++index) {
        const EpcmPage& page = snapshot.pages[index];
        if (page.valid) {
            runtime.page_index.emplace(PageKey{page.enclave_secs, page.address},
                                       index);
        }
    }
    return runtime;
}

const Secs* lookup_secs(const Snapshot& snapshot,
                        const RuntimeState& runtime,
                        std::uint64_t enclave_secs) noexcept {
    const auto it = runtime.secs_index.find(enclave_secs);
    if (it == runtime.secs_index.end()) {
        return nullptr;
    }
    return &snapshot.secs[it->second];
}

bool secinfo_matches(const EpcmPage& page, const SecInfo& secinfo) noexcept {
    return secinfo.page_type == page.pt && secinfo.r == page.r &&
           secinfo.w == page.w && secinfo.x == page.x;
}

void apply_eaug(Snapshot& snapshot,
                RuntimeState& runtime,
                const Secs& secs,
                const EdmmEvent& event,
                AuditReport& report,
                std::size_t event_index) {
    if (event.secinfo.page_type != PageType::Reg) {
        add_event_diagnostic(
            report, ErrorCode::EaugInvalidPageType, event, event_index,
            "EAUG must create a PT_REG page");
        return;
    }
    if (event.secinfo.x || (event.secinfo.w && !event.secinfo.r)) {
        add_event_diagnostic(
            report, ErrorCode::EaugInvalidPermissions, event, event_index,
            "EAUG initial permissions must be a subset of R|W and obey R when W is set");
        return;
    }
    if (!secs.initialized) {
        add_event_diagnostic(
            report, ErrorCode::EaugRequiresInitializedEnclave, event,
            event_index, "EAUG requires an initialized SECS");
        return;
    }
    if (!secs_has_valid_layout(secs) ||
        !page_inside_fence(secs, event.address)) {
        add_event_diagnostic(
            report, ErrorCode::EaugOutsideEnclave, event, event_index,
            "EAUG address is not a page strictly inside the SECS fence");
        return;
    }

    const PageKey key{event.enclave_secs, event.address};
    if (runtime.page_index.find(key) != runtime.page_index.end()) {
        add_event_diagnostic(
            report, ErrorCode::EaugAddressInUse, event, event_index,
            "EAUG linear address already has a valid EPCM page");
        return;
    }

    EpcmPage page;
    page.address = event.address;
    page.enclave_secs = event.enclave_secs;
    page.pt = PageType::Reg;
    page.valid = true;
    page.r = event.secinfo.r;
    page.w = event.secinfo.w;
    page.x = false;
    page.pending = true;

    const std::size_t page_index = snapshot.pages.size();
    snapshot.pages.push_back(page);
    runtime.pages.push_back(RuntimePage{});
    runtime.page_index.emplace(key, page_index);
}

void apply_emodpr(Snapshot& snapshot,
                  RuntimeState& runtime,
                  const EdmmEvent& event,
                  std::size_t page_index,
                  std::size_t event_index,
                  AuditReport& report,
                  const AuditPolicy& policy) {
    EpcmPage& page = snapshot.pages[page_index];
    RuntimePage& runtime_page = runtime.pages[page_index];

    if (event.secinfo.page_type != PageType::Reg) {
        add_event_diagnostic(
            report, ErrorCode::EmodprInvalidPageState, event, event_index,
            "EMODPR SECINFO page type must be PT_REG");
        return;
    }
    if (!page.valid || page.blocked || page.pending || page.modified ||
        page.pr || page.pt != PageType::Reg) {
        add_event_diagnostic(
            report, ErrorCode::EmodprInvalidPageState, event, event_index,
            "EMODPR requires VALID && !BLOCKED && !PENDING && !MODIFIED && !PR && PT_REG");
        return;
    }

    if ((event.secinfo.r && !page.r) || (event.secinfo.w && !page.w) ||
        (event.secinfo.x && !page.x)) {
        add_event_diagnostic(
            report, ErrorCode::EmodprPrivilegeEscalation, event, event_index,
            "EMODPR may only remove permissions or keep the existing set");
        return;
    }
    if (event.secinfo.w && !event.secinfo.r) {
        add_event_diagnostic(
            report, ErrorCode::EpcmWriteWithoutRead, event, event_index,
            "EMODPR target permissions cannot set W without R");
        return;
    }
    if (policy.strict_wx && event.secinfo.w && event.secinfo.x) {
        add_event_diagnostic(
            report, ErrorCode::EpcmWxViolation, event, event_index,
            "EMODPR target permissions violate strict W^X");
        return;
    }

    page.r = event.secinfo.r;
    page.w = event.secinfo.w;
    page.x = event.secinfo.x;
    page.pr = true;
    runtime_page.block_epoch = 0U;
    runtime_page.tlb_tracked = false;
}

void apply_emodt(Snapshot& snapshot,
                 RuntimeState& runtime,
                 const EdmmEvent& event,
                 std::size_t page_index,
                 std::size_t event_index,
                 AuditReport& report) {
    EpcmPage& page = snapshot.pages[page_index];
    RuntimePage& runtime_page = runtime.pages[page_index];

    if (event.secinfo.page_type != PageType::Trim) {
        add_event_diagnostic(
            report, ErrorCode::EmodtInvalidTargetType, event, event_index,
            "EMODT target page type must be PT_TRIM");
        return;
    }
    if (!page.valid || page.pt != PageType::Reg || page.pending ||
        page.modified || page.pr) {
        add_event_diagnostic(
            report, ErrorCode::EmodtInvalidPageState, event, event_index,
            "EMODT requires a non-pending, non-modified PT_REG page");
        return;
    }

    page.pt = PageType::Trim;
    page.modified = true;
    runtime_page.tlb_tracked = false;
}

void apply_eblock(Snapshot& snapshot,
                  RuntimeState& runtime,
                  const EdmmEvent& event,
                  std::size_t page_index) {
    EpcmPage& page = snapshot.pages[page_index];
    RuntimePage& runtime_page = runtime.pages[page_index];
    const auto enclave_it = runtime.enclaves.find(event.enclave_secs);
    const std::uint64_t epoch =
        enclave_it == runtime.enclaves.end()
            ? 0U
            : enclave_it->second.etrack_epoch;

    page.blocked = true;
    runtime_page.block_epoch = epoch;
    runtime_page.tlb_tracked = false;
}

void apply_etrack(Snapshot& snapshot,
                  RuntimeState& runtime,
                  const EdmmEvent& event,
                  std::size_t event_index,
                  AuditReport& report) {
    const auto enclave_it = runtime.enclaves.find(event.enclave_secs);
    if (enclave_it == runtime.enclaves.end()) {
        add_event_diagnostic(report, ErrorCode::EventUnknownEnclave, event,
                             event_index,
                             "ETRACK references an unknown ENCLAVESECS");
        return;
    }

    RuntimeEnclave& enclave = enclave_it->second;
    if (enclave.etrack_epoch != kMaxU64) {
        ++enclave.etrack_epoch;
    }

    for (std::size_t index = 0; index < snapshot.pages.size(); ++index) {
        const EpcmPage& page = snapshot.pages[index];
        RuntimePage& runtime_page = runtime.pages[index];
        if (page.valid && page.blocked &&
            page.enclave_secs == event.enclave_secs &&
            runtime_page.block_epoch <= enclave.etrack_epoch) {
            runtime_page.tlb_tracked = true;
        }
    }
}

void apply_eaccept(Snapshot& snapshot,
                   RuntimeState& runtime,
                   const EdmmEvent& event,
                   std::size_t page_index,
                   std::size_t event_index,
                   AuditReport& report) {
    EpcmPage& page = snapshot.pages[page_index];
    RuntimePage& runtime_page = runtime.pages[page_index];

    if (!page.pending && !page.pr && !page.modified) {
        add_event_diagnostic(
            report, ErrorCode::EacceptInvalidPageState, event, event_index,
            "EACCEPT requires a PENDING, PR, or MODIFIED page");
        return;
    }

    bool accepted = true;
    if (page.pr || page.modified) {
        if (!page.blocked) {
            add_event_diagnostic(
                report, ErrorCode::MissingEblockBarrier, event, event_index,
                "EACCEPT before EBLOCK cannot complete a permission/type change");
            add_event_diagnostic(
                report, ErrorCode::MissingEtrackTlbBarrier, event,
                event_index,
                "ETRACK cannot cover a page that has no EBLOCK epoch");
            accepted = false;
        } else if (!runtime_page.tlb_tracked) {
            add_event_diagnostic(
                report, ErrorCode::MissingEtrackTlbBarrier, event,
                event_index,
                "EACCEPT before ETRACK would retain stale high-privilege TLB entries");
            accepted = false;
        }
    }

    if (!secinfo_matches(page, event.secinfo)) {
        add_event_diagnostic(
            report, ErrorCode::EacceptSecinfoMismatch, event, event_index,
            "EACCEPT SECINFO does not exactly match the target page type and permissions");
        accepted = false;
    }

    if (!accepted) {
        return;
    }

    page.pending = false;
    page.pr = false;
    page.modified = false;
    page.blocked = false;
    runtime_page.block_epoch = 0U;
    runtime_page.tlb_tracked = false;
}

void apply_eremove(Snapshot& snapshot,
                   RuntimeState& runtime,
                   const EdmmEvent& event,
                   std::size_t page_index,
                   std::size_t event_index,
                   AuditReport& report) {
    EpcmPage& page = snapshot.pages[page_index];
    RuntimePage& runtime_page = runtime.pages[page_index];

    if (!is_page_type_valid(page.pt)) {
        add_event_diagnostic(
            report, ErrorCode::EremoveInvalidPageState, event, event_index,
            "EREMOVE cannot operate on an EPCM page with an invalid PT value");
        return;
    }
    if (page.pending || page.pr || page.modified || page.blocked) {
        add_event_diagnostic(
            report, ErrorCode::PrematureEremoveViolation, event, event_index,
            "EREMOVE is forbidden before EACCEPT and the EBLOCK/ETRACK barrier complete");
        return;
    }

    page.valid = false;
    page.r = false;
    page.w = false;
    page.x = false;
    page.pending = false;
    page.modified = false;
    page.pr = false;
    page.blocked = false;
    runtime_page.block_epoch = 0U;
    runtime_page.tlb_tracked = false;
    runtime.page_index.erase(PageKey{event.enclave_secs, event.address});
}

void replay_events(Snapshot& snapshot,
                   RuntimeState& runtime,
                   const std::vector<EdmmEvent>& events,
                   AuditReport& report,
                   const AuditPolicy& policy) {
    for (std::size_t event_index = 0; event_index < events.size();
         ++event_index) {
        const EdmmEvent& event = events[event_index];

        if (event.op != EdmmOp::Etrack &&
            event.address % kPageSize != 0U) {
            add_event_diagnostic(report, ErrorCode::EventAddressMisaligned,
                                 event, event_index,
                                 "EDMM page address is not 4 KiB aligned");
            continue;
        }

        const Secs* secs =
            lookup_secs(snapshot, runtime, event.enclave_secs);
        if (secs == nullptr) {
            add_event_diagnostic(report, ErrorCode::EventUnknownEnclave,
                                 event, event_index,
                                 "event references an unknown ENCLAVESECS");
            continue;
        }

        if (event.op == EdmmOp::Eaug) {
            apply_eaug(snapshot, runtime, *secs, event, report, event_index);
            continue;
        }
        if (event.op == EdmmOp::Etrack) {
            apply_etrack(snapshot, runtime, event, event_index, report);
            continue;
        }

        const auto page_it = runtime.page_index.find(
            PageKey{event.enclave_secs, event.address});
        if (page_it == runtime.page_index.end()) {
            add_event_diagnostic(report, ErrorCode::EventPageNotFound, event,
                                 event_index,
                                 "event references no valid EPCM page");
            continue;
        }
        const std::size_t page_index = page_it->second;

        switch (event.op) {
            case EdmmOp::Emodpr:
                apply_emodpr(snapshot, runtime, event, page_index,
                             event_index, report, policy);
                break;
            case EdmmOp::Emodt:
                apply_emodt(snapshot, runtime, event, page_index, event_index,
                            report);
                break;
            case EdmmOp::Eblock:
                apply_eblock(snapshot, runtime, event, page_index);
                break;
            case EdmmOp::Eaccept:
                apply_eaccept(snapshot, runtime, event, page_index,
                              event_index, report);
                break;
            case EdmmOp::Eremove:
                apply_eremove(snapshot, runtime, event, page_index,
                              event_index, report);
                break;
            case EdmmOp::Eaug:
            case EdmmOp::Etrack:
                break;
            default:
                add_event_diagnostic(
                    report, ErrorCode::InvalidEdmmOperation, event,
                    event_index, "unknown EDMM operation value");
                break;
        }
    }
}

}  // namespace

AuditReport validate_snapshot(const Snapshot& snapshot,
                              const AuditPolicy& policy) {
    AuditReport report;
    AnalysisContext context{snapshot, policy, report, {}, {}, {}};
    analyze_secs(context);
    analyze_pages(context);
    analyze_tcs_structure(context);
    analyze_tcs_final(context);
    analyze_steady_state(context);
    return report;
}

AuditReport audit_edmm(const Snapshot& initial,
                       const std::vector<EdmmEvent>& events,
                       Snapshot& final_snapshot,
                       const AuditPolicy& policy) {
    final_snapshot = initial;
    AuditReport report;
    AnalysisContext context{final_snapshot, policy, report, {}, {}, {}};

    analyze_secs(context);
    analyze_tcs_structure(context);

    RuntimeState runtime = build_runtime_state(final_snapshot);
    replay_events(final_snapshot, runtime, events, report, policy);

    analyze_pages(context);
    analyze_tcs_final(context);
    analyze_steady_state(context);
    return report;
}

AuditReport audit_edmm(const Snapshot& initial,
                       const std::vector<EdmmEvent>& events,
                       const AuditPolicy& policy) {
    Snapshot final_snapshot;
    return audit_edmm(initial, events, final_snapshot, policy);
}

}  // namespace sgx_audit
