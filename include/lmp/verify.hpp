// Link verification security boundary (BeginVerify / Test / LinkSummary).
//
//  * BeginVerify only opens a window for a registered, legitimate TE link and
//    allocates a process-unique Verify_ID plus the expected data-link cap
//    (Number_of_Data_Links, additionally bounded by the TE registration).
//  * Test must reference an active window owned by the same authorized peer
//    NODE_ID, must not claim a different TE link, and must not inject more
//    distinct data-link interface ids than the negotiated cap or the TE
//    link's allow-list.
//  * LinkSummary is accepted only when every claimed DATA_LINK interface was
//    actually observed in Test during this verification round.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace lmp {

enum class VerifyState : uint8_t {
    Active = 0,
    SummaryChecked = 1,
    Closed = 2,
    Expired = 3,
};

const char* verifyStateString(VerifyState state);

enum class VerifyError : uint8_t {
    None = 0,
    TeLinkNotRegistered,
    PeerMismatch,
    CapacityExceeded,
    BadBeginVerifyParameters,
    WindowAlreadyActive,
    VerifyIdNotFound,
    VerifyWindowInactive,
    TeLinkMismatch,
    TooManyDataLinks,
    UnauthorizedInterface,
    UnverifiedDataLink,
    SummaryCountExceeded,
};

const char* verifyErrorString(VerifyError error);

// Administrative registration of a legitimate TE link.
struct TeLinkRegistration {
    uint32_t te_link_id = 0;
    uint32_t authorized_peer_node_id = 0;
    uint32_t max_data_links = 0; // hard capacity ceiling
    // Empty allow-list means "any interface id"; otherwise every Test/Summary
    // interface id must be listed here.
    std::vector<uint32_t> allowed_interface_ids;
    uint32_t window_timeout_ms = 60000;
};

struct VerifyWindow {
    uint32_t verify_id = 0;
    uint32_t te_link_id = 0;
    uint32_t peer_node_id = 0;
    uint16_t max_data_links = 0; // Number_of_Data_Links for this round
    uint16_t verify_interval_ms = 0;
    uint64_t opened_at_ms = 0;
    VerifyState state = VerifyState::Active;
    std::vector<uint32_t> tested_interfaces; // distinct, insertion order
    std::vector<uint32_t> summarized_interfaces;
};

struct OpenWindowResult {
    bool ok = false;
    VerifyError error = VerifyError::None;
    uint32_t verify_id = 0;
};

struct TestAcceptance {
    bool accepted = false;
    VerifyError error = VerifyError::None;
    uint32_t verify_id = 0;
    std::size_t tested_count = 0;
};

struct SummaryCheckResult {
    bool accepted = false;
    VerifyError error = VerifyError::None;
    uint32_t verify_id = 0;
    std::vector<uint32_t> missing_interfaces;
};

class VerifyManager {
public:
    void registerTeLink(TeLinkRegistration registration);
    bool isTeLinkRegistered(uint32_t te_link_id) const;
    const TeLinkRegistration* findTeLink(uint32_t te_link_id) const;

    // Open a verification window for an authenticated BeginVerify.
    OpenWindowResult openWindow(uint32_t te_link_id, uint32_t peer_node_id,
                               uint16_t verify_interval_ms,
                               uint16_t number_of_data_links,
                               uint64_t now_ms);

    // Validate a Test message and record the observed data-link interface.
    // `claimed_te_link`/`has_te_link` carry an optional TE_LINK object in the
    // Test; `interface_id` is the DATA_LINK/INTERFACE_ID identity being tested.
    TestAcceptance acceptTest(uint32_t verify_id, uint32_t peer_node_id,
                              uint32_t claimed_te_link, bool has_te_link,
                              uint32_t interface_id, uint64_t now_ms);

    // Validate the LinkSummary DATA_LINK claim set against this round's tests.
    SummaryCheckResult checkLinkSummary(
        uint32_t verify_id, uint32_t peer_node_id, uint32_t te_link_id,
        const std::vector<uint32_t>& claimed_interface_ids, uint64_t now_ms);

    bool closeWindow(uint32_t verify_id);

    const VerifyWindow* findWindow(uint32_t verify_id) const;
    VerifyWindow* findWindowMutable(uint32_t verify_id);
    std::size_t activeWindowCount() const;

    // Mark timed-out Active windows as Expired.
    void expireWindows(uint64_t now_ms);

private:
    bool windowCurrentlyActive(const VerifyWindow& window,
                               uint64_t now_ms) const;
    bool interfaceAllowed(const TeLinkRegistration& registration,
                          uint32_t interface_id) const;

    std::vector<TeLinkRegistration> te_links_;
    std::vector<VerifyWindow> windows_;
    uint32_t next_verify_id_ = 1; // monotonic; ids are never reused
};

} // namespace lmp
