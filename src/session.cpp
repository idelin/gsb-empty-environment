#include "mioty/session.hpp"

namespace mioty {

const char* sessionStateName(SessionState state) {
    switch (state) {
        case SessionState::Unattached: return "UNATTACHED";
        case SessionState::AttachRequest: return "ATTACH_REQUEST";
        case SessionState::Attached: return "ATTACHED";
        case SessionState::Detached: return "DETACHED";
    }
    return "UNKNOWN";
}

Error SessionFsm::requestAttach() {
    if (state_ == SessionState::Unattached || state_ == SessionState::Detached) {
        state_ = SessionState::AttachRequest;
        reattachRequired_ = false;
        return Error::Ok;
    }
    return Error::IllegalStateTransition;
}

Error SessionFsm::confirmAttach() {
    if (state_ == SessionState::AttachRequest) {
        state_ = SessionState::Attached;
        reattachRequired_ = false;
        return Error::Ok;
    }
    return Error::IllegalStateTransition;
}

Error SessionFsm::rejectAttach() {
    if (state_ == SessionState::AttachRequest) {
        state_ = SessionState::Detached;
        return Error::Ok;
    }
    return Error::IllegalStateTransition;
}

Error SessionFsm::detach() {
    if (state_ == SessionState::Attached || state_ == SessionState::AttachRequest) {
        state_ = SessionState::Detached;
        return Error::Ok;
    }
    return Error::IllegalStateTransition;
}

Error SessionFsm::forceReattach() {
    state_ = SessionState::Detached;
    reattachRequired_ = true;
    return Error::Ok;
}

void SessionFsm::reset() {
    state_ = SessionState::Unattached;
    reattachRequired_ = false;
}

Error AddressRegistry::addMapping(const Eui64& eui, std::uint16_t shortAddress) {
    auto euiIt = euiToShort_.find(eui);
    if (euiIt != euiToShort_.end() && euiIt->second != shortAddress) {
        return Error::AddressMappingMismatch;
    }
    auto shortIt = shortToEui_.find(shortAddress);
    if (shortIt != shortToEui_.end() && shortIt->second != eui) {
        return Error::AddressMappingMismatch;
    }
    euiToShort_[eui] = shortAddress;
    shortToEui_[shortAddress] = eui;
    return Error::Ok;
}

void AddressRegistry::removeEui(const Eui64& eui) {
    auto it = euiToShort_.find(eui);
    if (it == euiToShort_.end()) return;
    const std::uint16_t shortAddress = it->second;
    euiToShort_.erase(it);
    shortToEui_.erase(shortAddress);
}

bool AddressRegistry::lookupShort(const Eui64& eui, std::uint16_t& shortAddress) const {
    auto it = euiToShort_.find(eui);
    if (it == euiToShort_.end()) return false;
    shortAddress = it->second;
    return true;
}

bool AddressRegistry::lookupEui(std::uint16_t shortAddress, Eui64& eui) const {
    auto it = shortToEui_.find(shortAddress);
    if (it == shortToEui_.end()) return false;
    eui = it->second;
    return true;
}

Error AddressRegistry::verifyMapping(const Eui64& eui, std::uint16_t shortAddress) const {
    std::uint16_t mapped = 0;
    if (!lookupShort(eui, mapped)) return Error::UnknownEui;
    if (mapped != shortAddress) return Error::AddressMappingMismatch;
    return Error::Ok;
}

TerminalSession::TerminalSession(Eui64 eui, std::uint16_t shortAddress, Bytes key)
    : eui_(eui), shortAddress_(shortAddress), key_(std::move(key)) {}

Error TerminalSession::rotateKey(Bytes newKey) {
    if (newKey.size() != AES_KEY_SIZE) return Error::BadKeyLength;
    key_ = std::move(newKey);
    return Error::Ok;
}

void TerminalSession::resetAssociation(std::uint32_t txStart) {
    rxWindow_.reset();
    txCounter_.reset(txStart);
    fsm_.reset();
}

} // namespace mioty
