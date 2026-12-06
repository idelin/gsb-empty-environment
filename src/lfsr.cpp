#include "p25_security/lfsr.hpp"

namespace p25sec {

Lfsr64::Lfsr64(std::uint64_t seed) noexcept : state_(seed == 0 ? 0x01ULL : seed) {}

std::uint64_t Lfsr64::next_state(std::uint64_t state) noexcept {
    const std::uint64_t shifted = state << 1;
    if ((state & kHighBit) != 0) {
        return shifted ^ kPolynomialLowerMask;
    }
    return shifted;
}

std::uint64_t Lfsr64::step() noexcept {
    state_ = next_state(state_);
    return state_;
}

std::uint64_t Lfsr64::advance(std::size_t steps) noexcept {
    for (std::size_t index = 0; index < steps; ++index) {
        step();
    }
    return state_;
}

std::array<int, 6> Lfsr64::tap_exponents() noexcept {
    return {62, 46, 38, 27, 15, 0};
}

bool mi_is_zero(const Mi& mi) noexcept {
    for (Byte value : mi) {
        if (value != 0) {
            return false;
        }
    }
    return true;
}

Mi roll_mi(const Mi& current, std::size_t superframes, MiLfsrWindow window) {
    Mi result = current;
    for (std::size_t step = 0; step < superframes; ++step) {
        if (window == MiLfsrWindow::First64Bits) {
            std::uint64_t state = load_be64(result.data());
            state = Lfsr64::next_state(state);
            store_be64(result.data(), state);
        } else {
            std::uint64_t state = load_be64(result.data() + 1);
            state = Lfsr64::next_state(state);
            store_be64(result.data() + 1, state);
        }
    }
    return result;
}

MiRoller::MiRoller(const Mi& initial, MiLfsrWindow window) noexcept
    : current_(initial),
      lfsr_(window == MiLfsrWindow::First64Bits ? load_be64(initial.data())
                                                 : load_be64(initial.data() + 1)),
      window_(window) {}

Mi MiRoller::advance(std::size_t superframes) {
    for (std::size_t step = 0; step < superframes; ++step) {
        lfsr_.step();
        if (window_ == MiLfsrWindow::First64Bits) {
            store_be64(current_.data(), lfsr_.state());
        } else {
            store_be64(current_.data() + 1, lfsr_.state());
        }
    }
    return current_;
}

} // namespace p25sec
