#pragma once

#include <cstdint>

#include "cxl/hdm/hdm_parser.h"
#include "cxl/hdm/hdm_types.h"

namespace cxl {
namespace hdm {

// Mutable model of a single HDM decoder block that enforces the CXL
// "Lock On Commit" programming rule. Once the decoder is committed with
// lock_on_commit set, every programming attempt is rejected until a reset.
class ProgrammableDecoder {
public:
    explicit ProgrammableDecoder(int index = 0);

    const DecoderConfig& config() const noexcept { return config_; }
    bool locked() const noexcept {
        return config_.control.lock_on_commit && config_.control.committed;
    }

    HdmResult<void> setBase(std::uint64_t base);
    HdmResult<void> setSize(std::uint64_t size);
    HdmResult<void> setInterleaveGranularity(std::uint8_t ig_code);
    HdmResult<void> setInterleaveWays(std::uint8_t iw_code);
    HdmResult<void> setTargetType(std::uint8_t target_type);
    HdmResult<void> setTargetList(std::uint64_t low, std::uint64_t high = 0);
    HdmResult<void> enableLockOnCommit(bool enable);

    // Write the Commit bit. A commit attempt is rejected for a decoder that
    // is already locked. Clearing Commit on a locked decoder is rejected too.
    HdmResult<void> setCommit(bool commit);

    // Hardware model helper: clears the transient Committing status and
    // latches Committed. Never allowed on a locked decoder.
    HdmResult<void> completeCommit();

    // Full reset (the only documented way out of Lock On Commit).
    void reset();

private:
    HdmResult<void> guardLocked(const char* operation) const;
    void refreshRawControl();

    DecoderConfig config_;
};

}  // namespace hdm
}  // namespace cxl
