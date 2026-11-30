#include "wg/replay.hpp"

namespace wg {

bool ReplayWindow::test(std::size_t distance) const noexcept {
    const std::size_t word = distance / 64U;
    const unsigned bit = static_cast<unsigned>(distance % 64U);
    return (bitmap_[word] & (1ULL << bit)) != 0;
}

void ReplayWindow::set(std::size_t distance) noexcept {
    const std::size_t word = distance / 64U;
    const unsigned bit = static_cast<unsigned>(distance % 64U);
    bitmap_[word] |= (1ULL << bit);
}

void ReplayWindow::shift(std::uint64_t distance) noexcept {
    if (distance >= static_cast<std::uint64_t>(kBits)) {
        bitmap_.fill(0);
        return;
    }

    const std::size_t word_shift =
        static_cast<std::size_t>(distance / 64U);
    const unsigned bit_shift =
        static_cast<unsigned>(distance % 64U);
    std::array<std::uint64_t, kWords> shifted{};

    for (std::size_t destination = kWords; destination > 0; --destination) {
        const std::size_t index = destination - 1U;
        if (index < word_shift) {
            continue;
        }
        std::uint64_t value = bitmap_[index - word_shift] << bit_shift;
        if (bit_shift != 0 && index > word_shift) {
            value |= bitmap_[index - word_shift - 1U] >> (64U - bit_shift);
        }
        shifted[index] = value;
    }
    bitmap_ = shifted;
}

bool ReplayWindow::accept(std::uint64_t sequence) {
    if (!initialized_) {
        initialized_ = true;
        highest_ = sequence;
        bitmap_.fill(0);
        set(0);
        return true;
    }

    if (sequence > highest_) {
        const std::uint64_t distance = sequence - highest_;
        shift(distance);
        highest_ = sequence;
        set(0);
        return true;
    }

    const std::uint64_t distance = highest_ - sequence;
    if (distance >= static_cast<std::uint64_t>(kBits)) {
        return false;
    }
    const std::size_t index = static_cast<std::size_t>(distance);
    if (test(index)) {
        return false;
    }
    set(index);
    return true;
}

void ReplayWindow::reset() noexcept {
    initialized_ = false;
    highest_ = 0;
    bitmap_.fill(0);
}

}  // namespace wg
