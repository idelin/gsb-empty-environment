#include "calypso/replay.hpp"

namespace calypso {

void ReplayGuard::checkOpenNonce(const Bytes& card_serial, const Bytes& card_challenge,
                                 const Bytes& sam_challenge) {
    Bytes key = concatBytes({card_serial, card_challenge, sam_challenge});
    if (!open_nonces_.insert(key).second) {
        throw CalypsoError(ErrorCode::ReplayDetected,
                           "replayed Open Secure Session challenge nonce");
    }
}

void ReplayGuard::checkCloseMac(const Bytes& close_mac) {
    if (close_mac.size() != 16) {
        throw CalypsoError(ErrorCode::InvalidArgument, "close MAC must be 16 bytes");
    }
    if (!close_macs_.insert(close_mac).second) {
        throw CalypsoError(ErrorCode::ReplayDetected, "replayed Close Secure Session MAC");
    }
}

void ReplayGuard::checkCloseMac(const Key16& close_mac) {
    checkCloseMac(Bytes(close_mac.begin(), close_mac.end()));
}

bool ReplayGuard::containsOpenNonce(const Bytes& card_serial, const Bytes& card_challenge,
                                    const Bytes& sam_challenge) const {
    return open_nonces_.find(concatBytes({card_serial, card_challenge, sam_challenge})) !=
           open_nonces_.end();
}

bool ReplayGuard::containsCloseMac(const Bytes& close_mac) const {
    return close_macs_.find(close_mac) != close_macs_.end();
}

void ReplayGuard::clear() {
    close_macs_.clear();
    open_nonces_.clear();
}

}  // namespace calypso
