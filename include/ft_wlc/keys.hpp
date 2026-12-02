#pragma once

#include "ft_wlc/crypto.hpp"
#include "ft_wlc/ie.hpp"

namespace ft_wlc {

struct FtDomainBinding {
    Bytes rootKey;                 // PMK / XXKey supplied by the EAP or PSK layer.
    Bytes ssid;                    // SSID from the frame, may be empty for tests.
    Bytes mdid;                    // Exactly two bytes from MDIE.
    Bytes r0khId;                  // R0KH-ID sub-element.
    Bytes r1khId;                  // R1KH-ID sub-element.
    MacAddress staMac;             // Supplicant STA MAC / S0KH-ID and S1KH-ID.
    MacAddress apMac;              // Target AP/BSSID MAC.
    Bytes snonce;                  // 32-byte SNonce from FTIE.
    Bytes anonce;                  // 32-byte ANonce from FTIE.
    std::size_t ptkLength = 48;    // KCK(16) || KEK(16) || TK(16) for CCMP.
};

struct FtKeySet {
    Bytes pmkR0;
    Bytes pmkr0Name;
    Bytes pmkR1;
    Bytes pmkr1Name;
    Bytes ptk;
    Bytes kck;
    Bytes kek;
    Bytes tk;
};

class FtKeyEngine {
public:
    explicit FtKeyEngine(HmacSha256Callback hmac);

    Status deriveRootHierarchy(const FtDomainBinding& binding, FtKeySet& keys) const;
    Status derivePtk(const FtDomainBinding& binding, FtKeySet& keys) const;
    Status deriveAll(const FtDomainBinding& binding, FtKeySet& keys) const;

    const HmacSha256Callback& hmacCallback() const noexcept { return hmac_; }

private:
    HmacSha256Callback hmac_;
};

}  // namespace ft_wlc
