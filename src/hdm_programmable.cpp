#include "cxl/hdm/hdm_programmable.h"

namespace cxl {
namespace hdm {

ProgrammableDecoder::ProgrammableDecoder(int index) {
    config_.index = index;
    config_.control.interleave_ways = 0;  // one-way default
    config_.raw_control = encodeControl(config_.control);
}

HdmResult<void> ProgrammableDecoder::guardLocked(
    const char* operation) const {
    if (locked()) {
        return HdmError(HdmCode::LockedDecoder,
                        std::string("operation blocked by Lock On Commit: ") +
                            operation);
    }
    return {};
}

void ProgrammableDecoder::refreshRawControl() {
    config_.raw_control = encodeControl(config_.control);
}

HdmResult<void> ProgrammableDecoder::setBase(std::uint64_t base) {
    if (!guardLocked("set Base").ok()) {
        return HdmError(HdmCode::LockedDecoder);
    }
    config_.hpa_base = base;
    return {};
}

HdmResult<void> ProgrammableDecoder::setSize(std::uint64_t size) {
    if (!guardLocked("set Size").ok()) {
        return HdmError(HdmCode::LockedDecoder);
    }
    config_.hpa_size = size;
    return {};
}

HdmResult<void> ProgrammableDecoder::setInterleaveGranularity(
    std::uint8_t ig_code) {
    if (!guardLocked("set Interleave Granularity").ok()) {
        return HdmError(HdmCode::LockedDecoder);
    }
    config_.control.interleave_granularity = ig_code;
    refreshRawControl();
    return {};
}

HdmResult<void> ProgrammableDecoder::setInterleaveWays(
    std::uint8_t iw_code) {
    if (!guardLocked("set Interleave Ways").ok()) {
        return HdmError(HdmCode::LockedDecoder);
    }
    config_.control.interleave_ways = iw_code;
    refreshRawControl();
    return {};
}

HdmResult<void> ProgrammableDecoder::setTargetType(
    std::uint8_t target_type) {
    if (!guardLocked("set Target Type").ok()) {
        return HdmError(HdmCode::LockedDecoder);
    }
    config_.control.target_type = target_type;
    refreshRawControl();
    return {};
}

HdmResult<void> ProgrammableDecoder::setTargetList(std::uint64_t low,
                                                   std::uint64_t high) {
    if (!guardLocked("set Target List").ok()) {
        return HdmError(HdmCode::LockedDecoder);
    }
    config_.target_list_low = low;
    config_.target_list_high = high;
    return {};
}

HdmResult<void> ProgrammableDecoder::enableLockOnCommit(bool enable) {
    if (!guardLocked("set Lock On Commit").ok()) {
        return HdmError(HdmCode::LockedDecoder);
    }
    config_.control.lock_on_commit = enable;
    refreshRawControl();
    return {};
}

HdmResult<void> ProgrammableDecoder::setCommit(bool commit) {
    if (locked()) {
        return HdmError(HdmCode::LockedDecoder,
                        commit
                            ? "re-commit blocked by Lock On Commit"
                            : "clearing Commit blocked by Lock On Commit");
    }
    config_.control.commit = commit;
    if (commit) {
        config_.control.committing = true;
    }
    refreshRawControl();
    return {};
}

HdmResult<void> ProgrammableDecoder::completeCommit() {
    if (locked()) {
        return HdmError(HdmCode::LockedDecoder,
                        "commit completion blocked by Lock On Commit");
    }
    if (!config_.control.commit || !config_.control.committing) {
        return HdmError(HdmCode::CommitStateConflict,
                        "completeCommit called without a pending commit");
    }
    config_.control.committing = false;
    config_.control.committed = true;
    refreshRawControl();
    return {};
}

void ProgrammableDecoder::reset() {
    const int index = config_.index;
    config_ = DecoderConfig{};
    config_.index = index;
    config_.raw_control = encodeControl(config_.control);
}

}  // namespace hdm
}  // namespace cxl
