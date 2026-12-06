#pragma once

#include <cstdint>
#include <memory>

#include "shim6/bytes.hpp"
#include "shim6/error.hpp"

namespace shim6 {

class RandomSource {
public:
    virtual ~RandomSource() = default;

    virtual std::uint32_t nextU32() = 0;
    virtual Result<Bytes> randomBytes(std::size_t length) = 0;
};

class SystemRandom : public RandomSource {
public:
    std::uint32_t nextU32() override;
    Result<Bytes> randomBytes(std::size_t length) override;
};

class FixedRandom : public RandomSource {
public:
    explicit FixedRandom(Bytes seed);
    explicit FixedRandom(std::uint32_t value);

    std::uint32_t nextU32() override;
    Result<Bytes> randomBytes(std::size_t length) override;

private:
    Bytes seed_;
    std::uint64_t counter_ = 0;
};

class Clock {
public:
    virtual ~Clock() = default;
    virtual std::uint64_t nowSeconds() const = 0;
};

class SystemClock : public Clock {
public:
    std::uint64_t nowSeconds() const override;
};

class FixedClock : public Clock {
public:
    explicit FixedClock(std::uint64_t now) : now_(now) {}

    std::uint64_t nowSeconds() const override { return now_; }
    void advance(std::uint64_t seconds) { now_ += seconds; }
    void set(std::uint64_t now) { now_ = now; }

private:
    std::uint64_t now_;
};

std::unique_ptr<RandomSource> makeSystemRandom();

} // namespace shim6
