#ifndef PEF_PAGE_OWNERSHIP_MONITOR_HPP
#define PEF_PAGE_OWNERSHIP_MONITOR_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pef {

inline constexpr std::uint64_t kPageSizeBytes = 65536;
inline constexpr unsigned kPageShift = 16;
inline constexpr std::uint8_t kDigestSize = 32;

using Lpid = std::uint16_t;
using GuestPhysicalAddress = std::uint64_t;
using FrameNumber = std::uint64_t;
using Epoch = std::uint64_t;
using TicketId = std::uint64_t;
using MappingId = std::uint64_t;
using EventSequence = std::uint64_t;

using Digest = std::array<std::uint8_t, kDigestSize>;

namespace hypercall {

inline constexpr std::uint32_t kUvEsm = 0xF110U;
inline constexpr std::uint32_t kUvPageIn = 0xF128U;
inline constexpr std::uint32_t kUvPageOut = 0xF12CU;
inline constexpr std::uint32_t kUvSharePage = 0xF130U;
inline constexpr std::uint32_t kUvUnsharePage = 0xF134U;
inline constexpr std::uint32_t kUvPageInvalidate = 0xF138U;
inline constexpr std::uint32_t kUvUnshareAllPages = 0xF140U;

} // namespace hypercall

enum class PageState : std::uint8_t {
    Normal,
    SecurePrivate,
    Shared,
    PagingOut,
    Pinned
};

enum class AccessMode : std::uint8_t {
    None,
    ReadOnly,
    ReadWrite,
    Execute
};

enum class RegistrationIntent : std::uint8_t {
    Normal,
    Private
};

enum class ErrorCode : std::uint16_t {
    Ok = 0,
    InvalidArgument,
    SvmNotFound,
    SvmAlreadyExists,
    SvmAlreadySecure,
    PageNotFound,
    PageAlreadyRegistered,
    StateConflict,
    NotSecurePrivate,
    NotShared,
    NotPinned,
    PinnedPage,
    SharedPage,
    PagingOutPage,
    ConcurrentPageOut,
    HostMappingDenied,
    HostMappingMissing,
    DuplicateHostFrame,
    FrameNotBound,
    ContentNotCleared,
    ClearEvidenceInvalid,
    HostMappingStillPresent,
    NotTargetSvm,
    DigestMismatch,
    EpochRollback,
    EpochMismatch,
    CrossLpidReuse,
    TicketNotFound,
    TicketConsumed,
    FrameMismatch,
    AnomalyQuarantined
};

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string detail;

    bool ok() const noexcept {
        return code == ErrorCode::Ok;
    }

    static Status success() {
        return Status{};
    }

    static Status failure(ErrorCode error_code, std::string detail = {}) {
        return Status{error_code, std::move(detail)};
    }
};

struct PageKey {
    Lpid lpid = 0;
    GuestPhysicalAddress guest_physical_address = 0;

    bool operator<(const PageKey& other) const noexcept {
        if (lpid != other.lpid) {
            return lpid < other.lpid;
        }
        return guest_physical_address < other.guest_physical_address;
    }

    bool operator==(const PageKey& other) const noexcept {
        return lpid == other.lpid &&
               guest_physical_address == other.guest_physical_address;
    }

    bool operator!=(const PageKey& other) const noexcept {
        return !(*this == other);
    }
};

struct PageAuthenticationBinding {
    Lpid lpid = 0;
    GuestPhysicalAddress guest_physical_address = 0;
    FrameNumber source_frame = 0;
    FrameNumber destination_frame = 0;
    Epoch epoch = 0;
    TicketId ticket_id = 0;
    Digest ciphertext_digest{};
};

using DigestFunction =
    std::function<Digest(const PageAuthenticationBinding& binding)>;

Digest sha256Bytes(const std::uint8_t* data, std::size_t size);
Digest sha256String(std::string_view text);
Digest defaultPageAuthenticationDigest(const PageAuthenticationBinding& binding);
const char* pageStateName(PageState state) noexcept;
const char* accessModeName(AccessMode access) noexcept;
const char* errorCodeName(ErrorCode code) noexcept;

struct PageRegistration {
    Lpid lpid = 0;
    GuestPhysicalAddress guest_physical_address = 0;
    FrameNumber host_frame = 0;
    RegistrationIntent intent = RegistrationIntent::Normal;
};

struct AnomalyRecord {
    EventSequence sequence = 0;
    ErrorCode code = ErrorCode::Ok;
    Epoch observed_epoch = 0;
    std::string detail;
};

struct OutboundTicket {
    TicketId ticket_id = 0;
    PageKey page;
    FrameNumber source_frame = 0;
    FrameNumber destination_frame = 0;
    Epoch epoch = 0;
    Digest ciphertext_digest{};
    Digest authentication_digest{};
    bool consumed = false;
    EventSequence created_sequence = 0;
};

struct PageRecord {
    PageKey key;
    PageState state = PageState::Normal;
    FrameNumber host_frame = 0;
    Epoch epoch = 0;
    Epoch last_accepted_epoch = 0;
    bool private_registered = false;
    bool private_content_cleared = false;
    std::uint32_t pin_count = 0;
    PageState state_before_pin = PageState::Normal;
    std::uint32_t host_mapping_count = 0;
    std::optional<OutboundTicket> outbound;
    std::optional<AnomalyRecord> anomaly;
    std::uint64_t version = 0;
};

enum class AuditEventType : std::uint16_t {
    SvmRegistered,
    EsmEntered,
    PageRegistered,
    PrivatePageEncrypted,
    ClearanceRecorded,
    ShareRequested,
    PageShared,
    UnshareRequested,
    PageRestoredPrivate,
    HostMappingAllowed,
    HostMappingDenied,
    HostMappingRemoved,
    PinApplied,
    PinReleased,
    PageOutAccepted,
    PageOutBound,
    PageInAccepted,
    PageInRestored,
    RaceDetected,
    DuplicateFrameRejected,
    SecurityAnomaly
};

struct AuditEvent {
    EventSequence sequence = 0;
    AuditEventType type = AuditEventType::PageRegistered;
    ErrorCode code = ErrorCode::Ok;
    PageKey page;
    FrameNumber frame = 0;
    Epoch epoch = 0;
    std::string detail;
};

using AuditSink = std::function<void(const AuditEvent& event)>;

struct MonitorStats {
    std::uint64_t svm_count = 0;
    std::uint64_t page_count = 0;
    std::uint64_t esm_count = 0;
    std::uint64_t page_out_count = 0;
    std::uint64_t page_in_count = 0;
    std::uint64_t share_count = 0;
    std::uint64_t unshare_count = 0;
    std::uint64_t host_mapping_count = 0;
    std::uint64_t host_mapping_denied_count = 0;
    std::uint64_t duplicate_frame_count = 0;
    std::uint64_t race_count = 0;
    std::uint64_t anomaly_count = 0;
};

struct ClearPrivateContentRequest {
    Lpid actor_lpid = 0;
    Lpid lpid = 0;
    GuestPhysicalAddress guest_physical_address = 0;
    bool full_64kib_zero_verified = false;
};

struct SharePageRequest {
    Lpid caller_lpid = 0;
    Lpid target_lpid = 0;
    GuestPhysicalAddress guest_physical_address = 0;
};

struct UnsharePageRequest {
    Lpid lpid = 0;
    GuestPhysicalAddress guest_physical_address = 0;
};

struct HostMapRequest {
    Lpid lpid = 0;
    GuestPhysicalAddress guest_physical_address = 0;
    FrameNumber frame = 0;
    AccessMode access = AccessMode::ReadOnly;
};

struct HostMapping {
    MappingId mapping_id = 0;
    PageKey page;
    FrameNumber frame = 0;
    AccessMode access = AccessMode::ReadOnly;
};

struct HostMappingResult {
    Status status;
    HostMapping mapping;
};

struct PageOutRequest {
    Lpid lpid = 0;
    GuestPhysicalAddress guest_physical_address = 0;
    FrameNumber destination_frame = 0;
    Digest ciphertext_digest{};
    std::uint64_t page_order = kPageShift;
};

struct PageOutResult {
    Status status;
    OutboundTicket ticket;
};

struct PageInRequest {
    Lpid lpid = 0;
    GuestPhysicalAddress guest_physical_address = 0;
    FrameNumber source_frame = 0;
    TicketId ticket_id = 0;
    Epoch epoch = 0;
    Digest ciphertext_digest{};
    Digest authentication_digest{};
    std::uint64_t page_order = kPageShift;
};

struct PageInResult {
    Status status;
    PageState state = PageState::Normal;
    Epoch accepted_epoch = 0;
};

class PageOwnershipMonitor {
public:
    explicit PageOwnershipMonitor(DigestFunction digest_function = {},
                                  AuditSink audit_sink = {});

    PageOwnershipMonitor(const PageOwnershipMonitor&) = delete;
    PageOwnershipMonitor& operator=(const PageOwnershipMonitor&) = delete;

    Status registerSvm(Lpid lpid);
    Status registerPage(const PageRegistration& request);
    Status enterSecureMode(Lpid lpid);

    Status clearPrivateContent(const ClearPrivateContentRequest& request);
    Status sharePage(const SharePageRequest& request);
    Status unsharePage(const UnsharePageRequest& request);

    HostMappingResult mapHostPage(const HostMapRequest& request);
    Status unmapHostPage(MappingId mapping_id);
    Status unmapAllHostPages(Lpid lpid, GuestPhysicalAddress guest_physical_address);

    Status pinPage(Lpid lpid, GuestPhysicalAddress guest_physical_address);
    Status unpinPage(Lpid lpid, GuestPhysicalAddress guest_physical_address);

    PageOutResult pageOut(const PageOutRequest& request);
    PageInResult pageIn(const PageInRequest& request);

    std::optional<PageRecord> page(Lpid lpid,
                                   GuestPhysicalAddress guest_physical_address) const;
    std::vector<PageRecord> pagesForLpid(Lpid lpid) const;
    std::optional<OutboundTicket> outboundTicket(TicketId ticket_id) const;
    MonitorStats stats() const;

    void setAuditSink(AuditSink audit_sink);

private:
    struct SvmRecord {
        Lpid lpid = 0;
        bool secure_mode = false;
        EventSequence registered_sequence = 0;
    };

    enum class FrameRole : std::uint8_t {
        PageBacking,
        OutboundCiphertext
    };

    struct FrameBinding {
        FrameNumber frame = 0;
        PageKey owner;
        FrameRole role = FrameRole::PageBacking;
        std::uint32_t mapping_count = 0;
    };

    mutable std::mutex mutex_;
    DigestFunction digest_function_;
    AuditSink audit_sink_;

    std::map<Lpid, SvmRecord> svms_;
    std::map<PageKey, PageRecord> pages_;
    std::map<FrameNumber, FrameBinding> frames_;
    std::map<MappingId, HostMapping> mappings_;
    std::map<TicketId, OutboundTicket> tickets_;
    std::map<Digest, TicketId> ciphertext_tickets_;

    MappingId next_mapping_id_ = 1;
    TicketId next_ticket_id_ = 1;
    EventSequence next_event_sequence_ = 1;
    MonitorStats stats_;

    void emitEventLocked(AuditEventType type,
                         const PageKey* page,
                         ErrorCode code,
                         std::string detail,
                         FrameNumber frame = 0,
                         Epoch epoch = 0);
    void quarantineLocked(PageRecord& page,
                          ErrorCode code,
                          std::string detail,
                          Epoch observed_epoch = 0);
    Digest authenticateLocked(const PageAuthenticationBinding& binding) const;
    Status validatePageOrder(std::uint64_t page_order) const;
    bool hasActiveHostMappingsLocked(const PageKey& key) const;
};

} // namespace pef

#endif
