#pragma once

#include "p25_security/lla.hpp"
#include "p25_security/sync.hpp"

#include <memory>

namespace p25sec {

class P25SecurityContext {
public:
    explicit P25SecurityContext(Aes256Key voice_key = {});

    void set_voice_key(const Aes256Key& key);
    const Aes256Key& voice_key() const noexcept { return voice_key_; }

    void provision_lla_key(const PrincipalKey& principal, const Aes128Key& lla_key);
    LlaStateMachine& lla() noexcept { return lla_; }
    const LlaStateMachine& lla() const noexcept { return lla_; }

    Error start_hdu_session(const PrincipalKey& principal, const CryptoDescriptor& hdu);
    SyncReport ingest_sync_frame(const PrincipalKey& principal, const CryptoDescriptor& frame);

    MiSyncTracker* sync_tracker(const PrincipalKey& principal);
    const MiSyncTracker* sync_tracker(const PrincipalKey& principal) const;

    Bytes encrypt_current_superframe(const PrincipalKey& principal, const Bytes& plaintext) const;
    Bytes decrypt_current_superframe(const PrincipalKey& principal, const Bytes& ciphertext) const;

    Bytes encrypt_with_mi(const CryptoDescriptor& descriptor, const Bytes& plaintext) const;

private:
    Aes256Key voice_key_{};
    LlaStateMachine lla_;
    std::map<PrincipalKey, std::unique_ptr<MiSyncTracker>> sync_trackers_;
};

} // namespace p25sec
