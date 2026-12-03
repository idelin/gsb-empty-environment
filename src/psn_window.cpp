#include "rdma_guard/psn_window.hpp"

#include <algorithm>

namespace rdma_guard {

const char* psnStatusName(PsnStatus status) {
    switch (status) {
        case PsnStatus::New: return "new";
        case PsnStatus::Duplicate: return "duplicate";
        case PsnStatus::StaleReplay: return "stale replay";
        case PsnStatus::TooFarAhead: return "too far ahead";
    }
    return "unknown";
}

PsnWindow::PsnWindow(uint32_t slots) {
    slots_ = std::clamp(slots, kMinPsnWindowSlots, kMaxPsnWindowSlots);
    words_.assign((static_cast<size_t>(slots_) + 63u) / 64u, 0);
}

void PsnWindow::reset(uint32_t initial_base) {
    base_ = initial_base & kPsnMask;
    std::fill(words_.begin(), words_.end(), 0);
}

uint32_t PsnWindow::offsetFromBase(uint32_t psn) const noexcept {
    return (psn + kPsnModulus - (base_ & kPsnMask)) & kPsnMask;
}

bool PsnWindow::bitAt(uint32_t offset) const noexcept {
    const size_t word = offset >> 6;
    const uint64_t mask = uint64_t{1} << (offset & 63u);
    return (words_[word] & mask) != 0;
}

void PsnWindow::setBit(uint32_t offset) {
    const size_t word = offset >> 6;
    words_[word] |= uint64_t{1} << (offset & 63u);
}

// Logical right shift of the little-endian bit array by `bits` positions:
// new bit i == old bit (i + bits). Used to retire the contiguous prefix.
void PsnWindow::shiftTowardZero(uint32_t bits) {
    if (bits == 0 || words_.empty()) {
        return;
    }
    const uint32_t word_shift = bits / 64u;
    const uint32_t bit_shift = bits % 64u;

    for (size_t i = 0; i < words_.size(); ++i) {
        uint64_t value = 0;
        const size_t source = i + word_shift;
        if (source < words_.size()) {
            value = words_[source] >> bit_shift;
            if (bit_shift != 0 && source + 1 < words_.size()) {
                value |= words_[source + 1] << (64u - bit_shift);
            }
        }
        words_[i] = value;
    }

    if (slots_ % 64u != 0) {
        words_.back() &= (uint64_t{1} << (slots_ % 64u)) - 1u;
    }
}

void PsnWindow::compact() {
    uint32_t advance = 0;
    while (advance < slots_ && bitAt(advance)) {
        ++advance;
    }
    if (advance == 0) {
        return;
    }
    shiftTowardZero(advance);
    base_ = (base_ + advance) & kPsnMask;
}

PsnStatus PsnWindow::inspect(uint32_t psn) const {
    const uint32_t offset = offsetFromBase(psn & kPsnMask);
    if (offset < slots_) {
        return bitAt(offset) ? PsnStatus::Duplicate : PsnStatus::New;
    }
    if (offset >= kPsnModulus - slots_) {
        return PsnStatus::StaleReplay;
    }
    return PsnStatus::TooFarAhead;
}

PsnStatus PsnWindow::check(uint32_t psn) {
    const PsnStatus status = inspect(psn);
    if (status == PsnStatus::New) {
        setBit(offsetFromBase(psn & kPsnMask));
        compact();
    }
    return status;
}

bool PsnWindow::isBehindBase(uint32_t psn) const {
    const uint32_t offset = offsetFromBase(psn & kPsnMask);
    return offset >= kPsnModulus - slots_;
}

}  // namespace rdma_guard
