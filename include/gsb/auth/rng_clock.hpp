#pragma once

#include <cstdint>
#include <memory>

namespace gsb::auth {

// Cryptographic-grade byte source. Production integrations may inject a
// hardware RNG; the library ships a std::random_device-backed default and a
// deterministic counter RNG for reproducible unit tests.
class IRng {
public:
  virtual ~IRng() = default;
  virtual void generate(std::uint8_t* output, std::size_t length) = 0;

  void fill(std::uint8_t* output, std::size_t length) { generate(output, length); }
};

class SystemRng : public IRng {
public:
  SystemRng();
  void generate(std::uint8_t* output, std::size_t length) override;

private:
  std::uint64_t state_;
};

// Deterministic splitmix64 stream: each run with the same seed emits the same
// byte sequence, while successive 16-byte challenges stay distinct.
class DeterministicRng : public IRng {
public:
  explicit DeterministicRng(std::uint64_t seed = 0x4753423131373730ULL);  // "GSB11770"
  void generate(std::uint8_t* output, std::size_t length) override;
  std::uint64_t wordsGenerated() const { return words_; }

private:
  std::uint64_t nextWord();
  std::uint64_t state_;
  std::uint64_t words_ = 0;
};

// Millisecond clock abstraction so expiry/future-window logic is testable.
class IClock {
public:
  virtual ~IClock() = default;
  virtual std::uint64_t nowMs() = 0;
};

class SystemClock : public IClock {
public:
  std::uint64_t nowMs() override;
};

class FakeClock : public IClock {
public:
  explicit FakeClock(std::uint64_t now_ms = 0) : now_ms_(now_ms) {}
  std::uint64_t nowMs() override { return now_ms_; }
  void set(std::uint64_t now_ms) { now_ms_ = now_ms; }
  void advance(std::uint64_t delta_ms) { now_ms_ += delta_ms; }

private:
  std::uint64_t now_ms_;
};

std::shared_ptr<IRng> defaultRng();
std::shared_ptr<IClock> defaultClock();

}  // namespace gsb::auth
