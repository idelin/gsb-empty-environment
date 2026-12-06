#include "av2/nonce.hpp"

#include <atomic>
#include <random>

namespace av2 {

std::uint32_t secureRandomNonce() {
    static std::atomic<std::uint32_t> counter{0};
    thread_local std::mt19937 engine = [] {
        std::random_device device;
        std::seed_seq seed{device(), device(), device(), device()};
        return std::mt19937(seed);
    }();

    for (;;) {
        const std::uint32_t value =
            engine() ^ counter.fetch_add(0x9E3779B9U,
                                          std::memory_order_relaxed);
        if (value != 0) {
            return value;
        }
    }
}

bool NonceHistory::seen(std::uint32_t nonce) const noexcept {
    std::uint32_t found = 0;
    for (const std::uint32_t stored : nonces_) {
        found |= stored == nonce ? 1U : 0U;
    }
    return found != 0;
}

void NonceHistory::remember(std::uint32_t nonce) noexcept {
    nonces_[next_] = nonce;
    next_ = (next_ + 1U) % nonces_.size();
}

}  // namespace av2
