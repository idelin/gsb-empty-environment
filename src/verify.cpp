#include "lmp/verify.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace lmp {

const char* verifyStateString(VerifyState state) {
    switch (state) {
    case VerifyState::Active: return "Active";
    case VerifyState::SummaryChecked: return "SummaryChecked";
    case VerifyState::Closed: return "Closed";
    case VerifyState::Expired: return "Expired";
    }
    return "Unknown";
}

const char* verifyErrorString(VerifyError error) {
    switch (error) {
    case VerifyError::None: return "none";
    case VerifyError::TeLinkNotRegistered: return "TE link not registered";
    case VerifyError::PeerMismatch: return "Verify_ID belongs to another peer";
    case VerifyError::CapacityExceeded: return "data link count exceeds TE capacity";
    case VerifyError::BadBeginVerifyParameters: return "bad BeginVerify parameters";
    case VerifyError::WindowAlreadyActive: return "verification window already active";
    case VerifyError::VerifyIdNotFound: return "unknown Verify_ID";
    case VerifyError::VerifyWindowInactive: return "verification window not active";
    case VerifyError::TeLinkMismatch: return "Verify_ID used on another TE link";
    case VerifyError::TooManyDataLinks: return "more data links than Number_of_Data_Links";
    case VerifyError::UnauthorizedInterface: return "interface id not authorized for TE link";
    case VerifyError::UnverifiedDataLink: return "DATA_LINK not tested this round";
    case VerifyError::SummaryCountExceeded: return "LinkSummary lists too many data links";
    }
    return "unknown verify error";
}

void VerifyManager::registerTeLink(TeLinkRegistration registration) {
    te_links_.push_back(std::move(registration));
}

const TeLinkRegistration* VerifyManager::findTeLink(uint32_t te_link_id) const {
    for (const TeLinkRegistration& link : te_links_) {
        if (link.te_link_id == te_link_id) {
            return &link;
        }
    }
    return nullptr;
}

bool VerifyManager::isTeLinkRegistered(uint32_t te_link_id) const {
    return findTeLink(te_link_id) != nullptr;
}

const VerifyWindow* VerifyManager::findWindow(uint32_t verify_id) const {
    for (const VerifyWindow& window : windows_) {
        if (window.verify_id == verify_id) {
            return &window;
        }
    }
    return nullptr;
}

VerifyWindow* VerifyManager::findWindowMutable(uint32_t verify_id) {
    for (VerifyWindow& window : windows_) {
        if (window.verify_id == verify_id) {
            return &window;
        }
    }
    return nullptr;
}

std::size_t VerifyManager::activeWindowCount() const {
    std::size_t count = 0;
    for (const VerifyWindow& window : windows_) {
        if (window.state == VerifyState::Active ||
            window.state == VerifyState::SummaryChecked) {
            ++count;
        }
    }
    return count;
}

bool VerifyManager::windowCurrentlyActive(const VerifyWindow& window,
                                        uint64_t now_ms) const {
    if (window.state != VerifyState::Active &&
        window.state != VerifyState::SummaryChecked) {
        return false;
    }
    const TeLinkRegistration* link = findTeLink(window.te_link_id);
    const uint32_t timeout = (link != nullptr && link->window_timeout_ms != 0U)
                                ? link->window_timeout_ms
                                : 60000U;
    if (now_ms >= window.opened_at_ms &&
        now_ms - window.opened_at_ms > static_cast<uint64_t>(timeout)) {
        return false;
    }
    return true;
}

bool VerifyManager::interfaceAllowed(const TeLinkRegistration& registration,
                                    uint32_t interface_id) const {
    if (registration.allowed_interface_ids.empty()) {
        return true;
    }
    return std::find(registration.allowed_interface_ids.begin(),
                     registration.allowed_interface_ids.end(),
                     interface_id) != registration.allowed_interface_ids.end();
}

OpenWindowResult VerifyManager::openWindow(uint32_t te_link_id,
                                          uint32_t peer_node_id,
                                          uint16_t verify_interval_ms,
                                          uint16_t number_of_data_links,
                                          uint64_t now_ms) {
    OpenWindowResult result;
    const TeLinkRegistration* link = findTeLink(te_link_id);
    if (link == nullptr) {
        result.error = VerifyError::TeLinkNotRegistered;
        return result;
    }
    if (link->authorized_peer_node_id != peer_node_id) {
        result.error = VerifyError::PeerMismatch;
        return result;
    }
    if (number_of_data_links == 0U) {
        result.error = VerifyError::BadBeginVerifyParameters;
        return result;
    }
    if (static_cast<uint32_t>(number_of_data_links) > link->max_data_links) {
        result.error = VerifyError::CapacityExceeded;
        return result;
    }
    for (const VerifyWindow& existing : windows_) {
        if (existing.te_link_id == te_link_id &&
            (existing.state == VerifyState::Active ||
             existing.state == VerifyState::SummaryChecked)) {
            result.error = VerifyError::WindowAlreadyActive;
            return result;
        }
    }

    VerifyWindow window;
    window.verify_id = next_verify_id_++; // monotonic, never reused
    window.te_link_id = te_link_id;
    window.peer_node_id = peer_node_id;
    window.max_data_links = number_of_data_links;
    window.verify_interval_ms = verify_interval_ms;
    window.opened_at_ms = now_ms;
    window.state = VerifyState::Active;
    windows_.push_back(std::move(window));

    result.ok = true;
    result.verify_id = windows_.back().verify_id;
    return result;
}

TestAcceptance VerifyManager::acceptTest(uint32_t verify_id,
                                         uint32_t peer_node_id,
                                         uint32_t claimed_te_link,
                                         bool has_te_link,
                                         uint32_t interface_id,
                                         uint64_t now_ms) {
    TestAcceptance result;
    result.verify_id = verify_id;

    VerifyWindow* window = findWindowMutable(verify_id);
    if (window == nullptr) {
        result.error = VerifyError::VerifyIdNotFound;
        return result;
    }
    if (!windowCurrentlyActive(*window, now_ms)) {
        if (window->state == VerifyState::Active ||
            window->state == VerifyState::SummaryChecked) {
            window->state = VerifyState::Expired;
        }
        result.error = VerifyError::VerifyWindowInactive;
        return result;
    }
    if (window->peer_node_id != peer_node_id) {
        result.error = VerifyError::PeerMismatch;
        return result;
    }
    if (has_te_link && claimed_te_link != window->te_link_id) {
        result.error = VerifyError::TeLinkMismatch;
        return result;
    }

    const TeLinkRegistration* link = findTeLink(window->te_link_id);
    if (link != nullptr && !interfaceAllowed(*link, interface_id)) {
        result.error = VerifyError::UnauthorizedInterface;
        return result;
    }

    const bool already_recorded =
        std::find(window->tested_interfaces.begin(),
                  window->tested_interfaces.end(),
                  interface_id) != window->tested_interfaces.end();
    if (!already_recorded &&
        static_cast<uint16_t>(window->tested_interfaces.size()) >=
            window->max_data_links) {
        result.error = VerifyError::TooManyDataLinks;
        return result;
    }

    if (!already_recorded) {
        window->tested_interfaces.push_back(interface_id);
    }
    result.accepted = true;
    result.tested_count = window->tested_interfaces.size();
    return result;
}

SummaryCheckResult VerifyManager::checkLinkSummary(
    uint32_t verify_id, uint32_t peer_node_id, uint32_t te_link_id,
    const std::vector<uint32_t>& claimed_interface_ids, uint64_t now_ms) {
    SummaryCheckResult result;
    result.verify_id = verify_id;

    VerifyWindow* window = findWindowMutable(verify_id);
    if (window == nullptr) {
        result.error = VerifyError::VerifyIdNotFound;
        return result;
    }
    if (!windowCurrentlyActive(*window, now_ms)) {
        result.error = VerifyError::VerifyWindowInactive;
        return result;
    }
    if (window->peer_node_id != peer_node_id) {
        result.error = VerifyError::PeerMismatch;
        return result;
    }
    if (te_link_id != window->te_link_id) {
        result.error = VerifyError::TeLinkMismatch;
        return result;
    }
    if (claimed_interface_ids.size() >
        static_cast<std::size_t>(window->max_data_links)) {
        result.error = VerifyError::SummaryCountExceeded;
        return result;
    }

    for (uint32_t interface_id : claimed_interface_ids) {
        const bool tested =
            std::find(window->tested_interfaces.begin(),
                      window->tested_interfaces.end(),
                      interface_id) != window->tested_interfaces.end();
        if (!tested) {
            result.missing_interfaces.push_back(interface_id);
        }
    }
    if (!result.missing_interfaces.empty()) {
        result.error = VerifyError::UnverifiedDataLink;
        return result;
    }

    window->summarized_interfaces = claimed_interface_ids;
    window->state = VerifyState::SummaryChecked;
    result.accepted = true;
    return result;
}

bool VerifyManager::closeWindow(uint32_t verify_id) {
    VerifyWindow* window = findWindowMutable(verify_id);
    if (window == nullptr) {
        return false;
    }
    window->state = VerifyState::Closed;
    return true;
}

void VerifyManager::expireWindows(uint64_t now_ms) {
    for (VerifyWindow& window : windows_) {
        if ((window.state == VerifyState::Active ||
             window.state == VerifyState::SummaryChecked) &&
            !windowCurrentlyActive(window, now_ms)) {
            window.state = VerifyState::Expired;
        }
    }
}

} // namespace lmp
