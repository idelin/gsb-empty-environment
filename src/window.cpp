#include "pkmv2/window.hpp"

#include <algorithm>

namespace pkmv2 {

PnWindow::PnWindow(std::size_t windowBits)
    : windowBits_(windowBits == 0 ? 64U : std::min<std::size_t>(64U, windowBits)) {}

PnVerdict PnWindow::inspect(std::uint32_t packetNumber) const {
    if (packetNumber > highest_) {
        return PnVerdict::Fresh;
    }

    const std::uint32_t distance = highest_ - packetNumber;
    if (distance >= windowBits_) {
        return PnVerdict::OutsideWindow;
    }

    const std::uint64_t bit = std::uint64_t{1} << distance;
    return (bitmap_ & bit) != 0 ? PnVerdict::Replay : PnVerdict::Fresh;
}

void PnWindow::commit(std::uint32_t packetNumber) {
    if (packetNumber > highest_) {
        const std::uint32_t delta = packetNumber - highest_;
        if (delta >= windowBits_) {
            bitmap_ = 0;
        } else {
            bitmap_ <<= delta;
            if (windowBits_ < 64U) {
                const std::uint64_t mask =
                    (std::uint64_t{1} << windowBits_) - 1U;
                bitmap_ &= mask;
            }
        }
        highest_ = packetNumber;
    }

    const std::uint32_t distance = highest_ - packetNumber;
    if (distance < 64U) {
        bitmap_ |= std::uint64_t{1} << distance;
    }
}

bool PnWindow::accept(std::uint32_t packetNumber) {
    if (inspect(packetNumber) != PnVerdict::Fresh) {
        return false;
    }
    commit(packetNumber);
    return true;
}

void PnWindow::reset() {
    highest_ = 0;
    bitmap_ = 0;
}

std::uint32_t PnWindow::highest() const {
    return highest_;
}

std::size_t PnWindow::windowSize() const {
    return windowBits_;
}

std::uint64_t PnWindow::bitmap() const {
    return bitmap_;
}

}  // namespace pkmv2
