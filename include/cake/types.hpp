// CAKE-style embedded queue management core.
//
// Base definitions: time representation, packets, DiffServ (Diffserv4) tin
// classification and a deterministic pseudo-random generator. The whole
// library is header-only and has zero external dependencies (C++17 only).
#ifndef CAKE_TYPES_HPP
#define CAKE_TYPES_HPP

#include <array>
#include <cstddef>
#include <cstdint>

namespace cake {

// All timestamps and durations are expressed in nanoseconds. Using an explicit
// unit makes the simulator fully deterministic across platforms.
using Time = std::int64_t;

constexpr Time kNanosecond = 1;
constexpr Time kMicrosecond = 1'000 * kNanosecond;
constexpr Time kMillisecond = 1'000 * kMicrosecond;
constexpr Time kSecond = 1'000 * kMillisecond;

// Four DiffServ tins, ordered from lowest to highest priority.
enum class Tin : std::uint8_t {
    Bulk = 0,       // CS1 / low priority scavenger traffic
    BestEffort = 1, // default / general traffic
    Video = 2,      // AF4x / CS4 signalling and video
    Voice = 3       // EF / CS5 low latency telephony
};

constexpr int kTinCount = 4;

inline constexpr const char* tin_name(Tin tin) noexcept {
    switch (tin) {
    case Tin::Bulk:
        return "Bulk";
    case Tin::BestEffort:
        return "BestEffort";
    case Tin::Video:
        return "Video";
    case Tin::Voice:
        return "Voice";
    }
    return "?";
}

// A single packet travelling through the scheduler.
struct Packet {
    std::uint64_t flow_id = 0; // host/port hash identifying the flow
    std::uint32_t length = 0;  // wire length in bytes
    Time enqueue_time = 0;     // timestamp captured on enqueue
    std::uint8_t dscp = 0;     // 6-bit differentiated services code point
    bool ecn_capable = false;  // ECT(0)/ECT(1): may receive a CE mark
    bool ce_marked = false;    // set when AQM marks instead of dropping
    std::uint64_t seq = 0;     // test/debug sequence number

    Time sojourn(Time now) const noexcept { return now - enqueue_time; }
};

// Diffserv4 mapping, matching the four-tin table used by the CAKE qdisc.
// `dscp` is the six-bit DSCP field (0..63), not the whole TOS byte.
//
//   Bulk       -> CS1 (scavenger)
//   Voice      -> EF / CS5 (low latency telephony)
//   Video      -> CS4 / AF4x (multimedia signalling and video)
//   BestEffort -> everything else, including CS6/CS7 routing control
inline Tin classify_tin(std::uint8_t dscp) noexcept {
    switch (dscp) {
    case 8:  // CS1
        return Tin::Bulk;
    case 24: // CS4
    case 26: // AF41
    case 28: // AF42
    case 30: // AF43
        return Tin::Video;
    case 40: // CS5
    case 46: // EF
        return Tin::Voice;
    default:
        return Tin::BestEffort;
    }
}

// SplitMix64 finaliser: turns a flow id into a well distributed hash.
inline std::uint64_t mix_hash(std::uint64_t x) noexcept {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

// Deterministic xorshift64* PRNG. A fixed seed makes every simulation run
// bit-for-bit reproducible, which is essential for AQM tests.
class Random {
public:
    explicit Random(std::uint64_t seed) noexcept
        : state_(seed != 0 ? seed : 0x9e3779b97f4a7c15ULL) {}

    std::uint64_t next_u64() noexcept {
        std::uint64_t x = state_;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        state_ = x;
        return x * 0x2545f4914f6cdd1dULL;
    }

    // Uniform value in [0, 2^16), directly comparable to BLUE's fixed point.
    std::uint32_t next_u16() noexcept {
        return static_cast<std::uint32_t>(next_u64() & 0xffffULL);
    }

private:
    std::uint64_t state_;
};

} // namespace cake

#endif // CAKE_TYPES_HPP
