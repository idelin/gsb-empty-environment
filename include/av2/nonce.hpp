#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace av2 {

using NonceGenerator = std::function<std::uint32_t()>;

std::uint32_t secureRandomNonce();

class NonceHistory {
 public:
    static constexpr std::size_t kCapacity = 32;

    bool seen(std::uint32_t nonce) const noexcept;
    void remember(std::uint32_t nonce) noexcept;

 private:
    std::array<std::uint32_t, kCapacity> nonces_{};
    std::size_t next_ = 0;
};

}  // namespace av2
