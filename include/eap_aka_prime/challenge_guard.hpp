#pragma once

#include "eap_aka_prime/crypto.hpp"
#include "eap_aka_prime/kdf_policy.hpp"
#include "eap_aka_prime/sqn.hpp"

namespace eapaka {

struct ChallengeGuardOptions {
    KdfPolicy kdf;
    std::string identity = "0555444333222111";
    unsigned sqn_index_bits = kDefaultSqnIndexBits;
    std::uint64_t sqn_delta = kDefaultSqnDelta;
    std::size_t max_sync_failures = 3;
    bool verify_autn_mac = true;
    bool verify_at_mac = true;
};

struct ChallengeVerdict {
    Status status;
    ParsedFrame frame;
    Bytes network_name;
    KdfSelection kdf;
    SqnComponents sqn;
    ChallengeVector aka;
    KeyMaterial keys;
    bool amf_separation_bit_set = false;
    bool autn_mac_valid = false;
    bool at_mac_valid = false;
    Bytes sync_failure;
    std::size_t sync_failures_sent = 0;
};

class ChallengeGuard {
public:
    ChallengeGuard(ChallengeGuardOptions options, HmacSha256Fn hmac,
                   MilenageAkFn derive_ak, MilenageChallengeFn milenage,
                   MilenageAutsGeneratorFn generate_auts = {});

    Status inspect(ByteView frame, ChallengeVerdict& verdict);

    SqnWindow& sqn_window() { return window_; }
    const SqnWindow& sqn_window() const { return window_; }
    ResyncBudget& resync_budget() { return budget_; }
    const ResyncBudget& resync_budget() const { return budget_; }

private:
    ChallengeGuardOptions options_;
    HmacSha256Fn hmac_;
    MilenageAkFn derive_ak_;
    MilenageChallengeFn milenage_;
    MilenageAutsGeneratorFn generate_auts_;
    SqnWindow window_;
    ResyncBudget budget_;
};

}  // namespace eapaka
