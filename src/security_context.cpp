#include "p25_security/security_context.hpp"

namespace p25sec {

P25SecurityContext::P25SecurityContext(Aes256Key voice_key) : voice_key_(voice_key) {}

void P25SecurityContext::set_voice_key(const Aes256Key& key) {
    voice_key_ = key;
}

void P25SecurityContext::provision_lla_key(const PrincipalKey& principal, const Aes128Key& lla_key) {
    lla_.provision_key(principal, lla_key);
}

Error P25SecurityContext::start_hdu_session(const PrincipalKey& principal,
                                           const CryptoDescriptor& hdu) {
    if (!principal.unit_id || !is_valid_unit_id(principal.unit_id) || !is_valid_nac(principal.nac)) {
        return principal.unit_id == 0 ? Error::InvalidUnitId : Error::InvalidNac;
    }
    if (hdu.nac != principal.nac) {
        return Error::NacMismatch;
    }
    const Error validation = validate_descriptor(hdu, AlgorithmPolicy::StrictAes256Only);
    if (validation != Error::Ok) {
        return validation;
    }
    sync_trackers_[principal] = std::make_unique<MiSyncTracker>(hdu.nac, hdu.mi);
    return Error::Ok;
}

SyncReport P25SecurityContext::ingest_sync_frame(const PrincipalKey& principal,
                                                 const CryptoDescriptor& frame) {
    const auto iterator = sync_trackers_.find(principal);
    if (iterator == sync_trackers_.end()) {
        SyncReport report;
        report.error = Error::UnknownPrincipal;
        report.mi = frame.mi;
        return report;
    }
    return iterator->second->observe(frame, AlgorithmPolicy::StrictAes256Only);
}

MiSyncTracker* P25SecurityContext::sync_tracker(const PrincipalKey& principal) {
    const auto iterator = sync_trackers_.find(principal);
    return iterator == sync_trackers_.end() ? nullptr : iterator->second.get();
}

const MiSyncTracker* P25SecurityContext::sync_tracker(const PrincipalKey& principal) const {
    const auto iterator = sync_trackers_.find(principal);
    return iterator == sync_trackers_.end() ? nullptr : iterator->second.get();
}

Bytes P25SecurityContext::encrypt_current_superframe(const PrincipalKey& principal,
                                                     const Bytes& plaintext) const {
    const MiSyncTracker* tracker = sync_tracker(principal);
    if (tracker == nullptr) {
        return {};
    }
    return aes256_ofb_crypt(voice_key_, tracker->expected_mi(), plaintext);
}

Bytes P25SecurityContext::decrypt_current_superframe(const PrincipalKey& principal,
                                                     const Bytes& ciphertext) const {
    return encrypt_current_superframe(principal, ciphertext);
}

Bytes P25SecurityContext::encrypt_with_mi(const CryptoDescriptor& descriptor,
                                         const Bytes& plaintext) const {
    if (descriptor.algid != kAlgidAes256) {
        return {};
    }
    return aes256_ofb_crypt(voice_key_, descriptor.mi, plaintext);
}

} // namespace p25sec
