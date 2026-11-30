#ifndef SGX_AUDIT_EPCM_AUDIT_H
#define SGX_AUDIT_EPCM_AUDIT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sgx_audit {

inline constexpr std::uint64_t kPageSize = 4096U;

// EPCM page type values follow the Intel SGX ENCLS page-type encoding.
enum class PageType : std::uint8_t {
    Secs = 0,
    Tcs = 1,
    Reg = 2,
    Va = 3,
    Trim = 4,
    SsFirst = 5,
    SsRest = 6,
};

enum class ErrorCode : std::uint16_t {
    SecsInvalidSize,
    SecsInvalidAlignment,
    SecsRangeOverflow,
    DuplicateSecsId,

    EpcmAddressMisaligned,
    InvalidPageType,
    UnknownEnclaveSecs,
    PageOutsideSecsFence,
    EpcmDuplicateAddress,
    EpcmWriteWithoutRead,
    EpcmWxViolation,
    SecsTcsPermissionsNonzero,
    PendingExecutablePage,

    InvalidEdmmOperation,
    EventAddressMisaligned,
    EventUnknownEnclave,
    EventPageNotFound,
    EaugRequiresInitializedEnclave,
    EaugOutsideEnclave,
    EaugAddressInUse,
    EaugInvalidPermissions,
    EaugInvalidPageType,
    EmodprInvalidPageState,
    EmodprPrivilegeEscalation,
    MissingEblockBarrier,
    MissingEtrackTlbBarrier,
    EacceptSecinfoMismatch,
    EacceptInvalidPageState,
    EmodtInvalidPageState,
    EmodtInvalidTargetType,
    PrematureEremoveViolation,
    EremoveInvalidPageState,
    UnacceptedPermissionChange,

    TcsPageNotFound,
    TcsInvalidNssa,
    TcsInvalidCssa,
    TcsAddressOverflow,
    TcsOffsetOutsideEnclave,
    DuplicateTcsConfig,
    TcsInvalidEntryPage,
    TcsInvalidSsaPage,
    InvalidSsaFrameSize,

    DanglingModifiedPage,
};

// Returns the stable diagnostic label used by audit reports.
const char* to_string(ErrorCode code) noexcept;

struct Diagnostic {
    ErrorCode code{};
    std::uint64_t enclave_secs{};
    std::uint64_t address{};
    std::string detail;
    bool event_scoped{false};
    std::size_t event_index{0};
};

class AuditReport {
public:
    bool ok() const noexcept { return diagnostics_.empty(); }
    bool contains(ErrorCode code) const noexcept;

    const std::vector<Diagnostic>& diagnostics() const noexcept {
        return diagnostics_;
    }

    void add(Diagnostic diagnostic);

private:
    std::vector<Diagnostic> diagnostics_;
};

struct Secs {
    // Identifier referenced by EpcmPage::enclave_secs.
    std::uint64_t enclave_secs{};
    std::uint64_t base_addr{};
    std::uint64_t size{};
    bool initialized{false};
};

struct EpcmPage {
    std::uint64_t address{};
    std::uint64_t enclave_secs{};
    PageType pt{PageType::Reg};
    bool valid{false};
    bool r{false};
    bool w{false};
    bool x{false};
    bool pending{false};
    bool modified{false};
    bool pr{false};
    bool blocked{false};
};

struct TcsConfig {
    std::uint64_t enclave_secs{};
    std::uint64_t address{};
    std::uint64_t oentry{};
    std::uint64_t ossa{};
    std::uint32_t nssa{0};
    std::uint32_t cssa{0};
    std::uint64_t ofsbase{};
    std::uint64_t ogsbase{};
};

struct Snapshot {
    std::vector<Secs> secs;
    std::vector<EpcmPage> pages;
    std::vector<TcsConfig> tcs;
};

struct SecInfo {
    PageType page_type{PageType::Reg};
    bool r{false};
    bool w{false};
    bool x{false};
};

enum class EdmmOp : std::uint8_t {
    Eaug,
    Emodpr,
    Emodt,
    Eblock,
    Etrack,
    Eaccept,
    Eremove,
};

struct EdmmEvent {
    EdmmOp op{EdmmOp::Eblock};
    std::uint64_t enclave_secs{};
    std::uint64_t address{};

    // EAUG: requested initial permissions and page type (must be PT_REG).
    // EMODPR: requested reduced permissions and page type (must be PT_REG).
    // EMODT: target page type (must be PT_TRIM).
    // EACCEPT: exact expected SECINFO (page type and R/W/X bits).
    SecInfo secinfo{};
};

struct AuditPolicy {
    bool strict_wx{true};
    bool require_steady_state{true};
    std::uint64_t ssa_frame_size{kPageSize};
};

// Performs a full audit of one final EPCM snapshot: SECS fences, page
// invariants, TCS entry/SSA closure, and residual unaccepted page state.
AuditReport validate_snapshot(const Snapshot& snapshot,
                              const AuditPolicy& policy = {});

// Replays EDMM events in order and audits the resulting final snapshot.
AuditReport audit_edmm(const Snapshot& initial,
                       const std::vector<EdmmEvent>& events,
                       const AuditPolicy& policy = {});

// Same as above, additionally returning the replayed final snapshot.
AuditReport audit_edmm(const Snapshot& initial,
                       const std::vector<EdmmEvent>& events,
                       Snapshot& final_snapshot,
                       const AuditPolicy& policy = {});

}  // namespace sgx_audit

#endif  // SGX_AUDIT_EPCM_AUDIT_H
