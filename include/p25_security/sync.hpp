#pragma once

#include "p25_security/frame.hpp"
#include "p25_security/lfsr.hpp"

#include <set>
#include <vector>

namespace p25sec {

enum class SyncOutcome {
    CurrentEpoch,
    Advanced,
    Rejected,
};

struct SyncReport {
    SyncOutcome outcome = SyncOutcome::Rejected;
    Error error = Error::Ok;
    std::uint64_t superframe_index = 0;
    std::size_t advanced_superframes = 0;
    Mi mi{};
};

class MiSyncTracker {
public:
    MiSyncTracker(std::uint16_t nac, const Mi& initial_mi,
                  MiLfsrWindow window = MiLfsrWindow::First64Bits,
                  std::size_t maximum_forward_gap = 32);

    std::uint16_t nac() const noexcept { return nac_; }
    const Mi& expected_mi() const noexcept { return expected_mi_; }
    std::uint64_t superframe_index() const noexcept { return superframe_index_; }
    const std::set<Mi>& observed_mis() const noexcept { return observed_mis_; }
    const std::vector<Mi>& mi_history() const noexcept { return mi_history_; }

    SyncReport observe(const CryptoDescriptor& descriptor,
                      AlgorithmPolicy policy = AlgorithmPolicy::StrictAes256Only);
    SyncReport advance_superframe(std::size_t count = 1);

    bool is_known_mi(const Mi& mi) const;

private:
    void remember(const Mi& mi);
    SyncReport reject(Error error, const Mi& mi) const;

    std::uint16_t nac_;
    Mi expected_mi_;
    MiLfsrWindow window_;
    std::size_t maximum_forward_gap_;
    std::uint64_t superframe_index_ = 0;
    std::set<Mi> observed_mis_;
    std::vector<Mi> mi_history_;
};

} // namespace p25sec
