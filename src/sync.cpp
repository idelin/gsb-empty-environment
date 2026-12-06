#include "p25_security/sync.hpp"

namespace p25sec {

MiSyncTracker::MiSyncTracker(std::uint16_t nac, const Mi& initial_mi,
                             MiLfsrWindow window, std::size_t maximum_forward_gap)
    : nac_(nac),
      expected_mi_(initial_mi),
      window_(window),
      maximum_forward_gap_(maximum_forward_gap == 0 ? 1U : maximum_forward_gap) {
    remember(expected_mi_);
}

void MiSyncTracker::remember(const Mi& mi) {
    if (observed_mis_.insert(mi).second) {
        mi_history_.push_back(mi);
    }
}

bool MiSyncTracker::is_known_mi(const Mi& mi) const {
    return observed_mis_.find(mi) != observed_mis_.end();
}

SyncReport MiSyncTracker::reject(Error error, const Mi& mi) const {
    SyncReport report;
    report.outcome = SyncOutcome::Rejected;
    report.error = error;
    report.superframe_index = superframe_index_;
    report.mi = mi;
    return report;
}

SyncReport MiSyncTracker::advance_superframe(std::size_t count) {
    for (std::size_t index = 0; index < count; ++index) {
        expected_mi_ = roll_mi(expected_mi_, 1, window_);
        remember(expected_mi_);
        ++superframe_index_;
    }
    SyncReport report;
    report.outcome = SyncOutcome::Advanced;
    report.error = Error::Ok;
    report.superframe_index = superframe_index_;
    report.advanced_superframes = count;
    report.mi = expected_mi_;
    return report;
}

SyncReport MiSyncTracker::observe(const CryptoDescriptor& descriptor, AlgorithmPolicy policy) {
    const Error validation_error = validate_descriptor(descriptor, policy);
    if (validation_error != Error::Ok) {
        return reject(validation_error, descriptor.mi);
    }
    if (descriptor.nac != nac_) {
        return reject(Error::NacMismatch, descriptor.mi);
    }

    if (descriptor.mi == expected_mi_) {
        SyncReport report;
        report.outcome = SyncOutcome::CurrentEpoch;
        report.error = Error::Ok;
        report.superframe_index = superframe_index_;
        report.mi = descriptor.mi;
        return report;
    }

    if (is_known_mi(descriptor.mi)) {
        return reject(Error::MiReplay, descriptor.mi);
    }

    Mi candidate = expected_mi_;
    for (std::size_t gap = 1; gap <= maximum_forward_gap_; ++gap) {
        candidate = roll_mi(candidate, 1, window_);
        if (candidate == descriptor.mi) {
            SyncReport advanced = advance_superframe(gap);
            advanced.outcome = SyncOutcome::Advanced;
            advanced.advanced_superframes = gap;
            return advanced;
        }
    }

    return reject(Error::SyncDesynchronization, descriptor.mi);
}

} // namespace p25sec
