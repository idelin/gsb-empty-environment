#include "rail50159/sequence_window.hpp"

#include <algorithm>

namespace rail50159 {

SequenceWindow::SequenceWindow(std::size_t window_size, std::uint64_t initial_extended)
    : window_size_(window_size == 0 ? 64U : (window_size > 4096U ? 4096U : window_size)),
      next_expected_(initial_extended),
      seen_(window_size_, 0) {}

SequenceWindow::Check SequenceWindow::checkAndMark(std::uint32_t wire_sequence) {
    Check result;
    result.wire_sequence = wire_sequence;

    const std::uint32_t low_expected = static_cast<std::uint32_t>(next_expected_);
    const std::uint32_t modulo_difference = wire_sequence - low_expected;
    const std::int64_t signed_difference =
        (modulo_difference <= 0x7FFFFFFFU)
            ? static_cast<std::int64_t>(modulo_difference)
            : static_cast<std::int64_t>(modulo_difference) - 0x100000000LL;
    const std::int64_t candidate_signed =
        static_cast<std::int64_t>(next_expected_) + signed_difference;

    if (candidate_signed < 0) {
        result.code = ErrorCode::SequenceReplay;
        result.extended_sequence = 0;
        return result;
    }

    const std::uint64_t candidate = static_cast<std::uint64_t>(candidate_signed);
    result.extended_sequence = candidate;

    if (candidate < next_expected_) {
        result.code = ErrorCode::SequenceReplay;
        return result;
    }

    const std::uint64_t offset64 = candidate - next_expected_;
    if (offset64 >= window_size_) {
        result.code = ErrorCode::SequenceWindowOverflow;
        return result;
    }

    const std::size_t offset = static_cast<std::size_t>(offset64);
    if (seen_[offset] != 0U) {
        result.code = ErrorCode::SequenceDuplicate;
        return result;
    }

    seen_[offset] = 1U;
    result.newly_accepted = true;
    ++accepted_count_;

    std::size_t contiguous = 0;
    while (contiguous < window_size_ && seen_[contiguous] != 0U) {
        seen_[contiguous] = 0U;
        ++contiguous;
        ++next_expected_;
    }

    if (contiguous > 0U) {
        std::move(seen_.begin() + static_cast<std::ptrdiff_t>(contiguous), seen_.end(),
                  seen_.begin());
        std::fill(seen_.end() - static_cast<std::ptrdiff_t>(contiguous), seen_.end(), 0U);
        result.advanced = true;
    }

    return result;
}

void SequenceWindow::reset(std::uint64_t initial_extended) {
    next_expected_ = initial_extended;
    seen_.assign(window_size_, 0U);
    accepted_count_ = 0;
}

std::uint64_t SequenceWindow::nextExpected() const noexcept {
    return next_expected_;
}

std::size_t SequenceWindow::windowSize() const noexcept {
    return window_size_;
}

std::uint64_t SequenceWindow::acceptedCount() const noexcept {
    return accepted_count_;
}

}  // namespace rail50159
