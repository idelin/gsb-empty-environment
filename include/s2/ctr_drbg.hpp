#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "s2/aes128.hpp"
#include "s2/bytes.hpp"
#include "s2/error.hpp"

namespace s2 {

class CtrDrbgAes128 {
public:
    struct State {
        Aes128Key key{};
        AesBlock value{};
        std::uint64_t reseed_counter = 1;
        bool instantiated = false;
    };

    CtrDrbgAes128() = default;

    S2Status instantiate(ByteSpan seed_material);
    S2Status reseed(ByteSpan seed_material);
    S2Status generate(Byte* output, std::size_t length, ByteSpan additional_input = {});

    ByteVector generate(std::size_t length);
    std::array<Byte, 13> generateNonce13();

    bool instantiated() const { return state_.instantiated; }
    State snapshot() const { return state_; }
    void restore(const State& state) { state_ = state; }

private:
    static constexpr std::size_t kSeedLength = 32;

    void update(ByteSpan provided_data);
    void incrementValue();
    S2Status generateWithState(Byte* output, std::size_t length);

    State state_{};
};

}  // namespace s2
