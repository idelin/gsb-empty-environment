#pragma once

#include <set>
#include <string>

#include "calypso/common.hpp"

namespace calypso {

// Process-local replay cache for challenge nonces and close MAC values.
// A deployment can share one instance across SAM sessions or persist its
// encrypted/protected state according to the host security policy.
class ReplayGuard {
public:
    void checkOpenNonce(const Bytes& card_serial, const Bytes& card_challenge,
                        const Bytes& sam_challenge);

    void checkCloseMac(const Bytes& close_mac);
    void checkCloseMac(const Key16& close_mac);

    bool containsOpenNonce(const Bytes& card_serial, const Bytes& card_challenge,
                           const Bytes& sam_challenge) const;
    bool containsCloseMac(const Bytes& close_mac) const;

    std::size_t openNonceCount() const noexcept { return open_nonces_.size(); }
    std::size_t closeMacCount() const noexcept { return close_macs_.size(); }
    void clear();

private:
    std::set<Bytes> open_nonces_;
    std::set<Bytes> close_macs_;
};

}  // namespace calypso
