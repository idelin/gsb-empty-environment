#pragma once

#include "pkmv2/bytes.hpp"

#include <cstdint>
#include <memory>

namespace pkmv2 {

class Clock {
public:
    virtual ~Clock() = default;
    virtual std::uint64_t nowMillis() const = 0;
};

class SystemClock final : public Clock {
public:
    std::uint64_t nowMillis() const override;
};

class ManualClock final : public Clock {
public:
    explicit ManualClock(std::uint64_t nowMillis = 0);

    std::uint64_t nowMillis() const override;
    void advance(std::uint64_t milliseconds);
    void set(std::uint64_t nowMillis);

private:
    std::uint64_t nowMillis_;
};

class RandomSource {
public:
    virtual ~RandomSource() = default;
    virtual void fill(Byte* output, std::size_t size) = 0;

    Bytes generate(std::size_t size);
    template <std::size_t N>
    FixedBytes<N> generateFixed() {
        FixedBytes<N> value{};
        fill(value.data(), N);
        return value;
    }
};

class SystemRandom final : public RandomSource {
public:
    void fill(Byte* output, std::size_t size) override;
};

class DeterministicRandom final : public RandomSource {
public:
    explicit DeterministicRandom(std::uint64_t seed = 0x504B4D7632ULL);

    void fill(Byte* output, std::size_t size) override;

private:
    std::uint64_t seed_;
    std::uint64_t callCount_ = 0;
};

std::shared_ptr<Clock> defaultClock();
std::shared_ptr<RandomSource> defaultRandom();

}  // namespace pkmv2
