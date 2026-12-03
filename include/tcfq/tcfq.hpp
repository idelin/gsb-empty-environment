// tcfq - embeddable C++17 tc-fq style EDT scheduling / pacing library.
//
// This header is the complete public API. The implementation lives in
// src/tcfq_scheduler.cpp and is built into the static library target `tcfq`.
//
// Time model
// ----------
// All timestamps are monotonic virtual nanoseconds (`tcfq::Nanoseconds`).
// The engine never reads the wall clock: the embedding driver advances time
// with `FqScheduler::advance_to()` / passes `now_ns` to `dequeue()`, which
// makes the scheduler fully deterministic and testable.
//
// Rate model
// ----------
// Rates are expressed in *bytes per second* (`tcfq::RateBytesPerSecond`),
// never bits. A per-flow local pacing rate is coordinated with the optional
// port-global maximum rate by taking the effective rate
// `min(flow_rate, port_max_rate)` (a zero rate means "unlimited" for that
// dimension).

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace tcfq {

using Nanoseconds = std::int64_t;
using ByteCount = std::uint64_t;
using RateBytesPerSecond = std::uint64_t;
using FlowId = std::uint64_t;
using PacketId = std::uint64_t;

constexpr Nanoseconds kNanosecond = 1;
constexpr Nanoseconds kMicrosecondNs = 1'000;
constexpr Nanoseconds kMillisecondNs = 1'000'000;
constexpr Nanoseconds kSecondNs = 1'000'000'000;

// Convert a line rate given in bits/s to the bytes/s unit used by the API.
inline RateBytesPerSecond rate_from_bits_per_second(std::uint64_t bits_per_second) {
    return bits_per_second / 8;
}

// Convert a line rate given in megabits/s (network convention, 1 Mbps =
// 1_000_000 bit/s) to bytes/s.
inline RateBytesPerSecond rate_from_megabits_per_second(double megabits_per_second) {
    return static_cast<RateBytesPerSecond>(megabits_per_second * 1'000'000.0 / 8.0);
}

// Five-tuple identifying a network flow (IPv4/IPv6 addresses are carried as
// opaque 32/128-bit words; the library has no address-family dependency).
struct FlowKey {
    std::uint32_t src_addr = 0;
    std::uint32_t dst_addr = 0;
    std::uint16_t src_port = 0;
    std::uint16_t dst_port = 0;
    std::uint8_t protocol = 0; // e.g. 6 = TCP, 17 = UDP

    static FlowKey ipv4(std::uint32_t src_addr, std::uint16_t src_port,
                        std::uint32_t dst_addr, std::uint16_t dst_port,
                        std::uint8_t protocol = 6) {
        FlowKey key;
        key.src_addr = src_addr;
        key.dst_addr = dst_addr;
        key.src_port = src_port;
        key.dst_port = dst_port;
        key.protocol = protocol;
        return key;
    }

    bool operator==(const FlowKey& other) const noexcept {
        return src_addr == other.src_addr && dst_addr == other.dst_addr &&
               src_port == other.src_port && dst_port == other.dst_port &&
               protocol == other.protocol;
    }

    bool operator!=(const FlowKey& other) const noexcept {
        return !(*this == other);
    }
};

// Deterministic, well-mixed hash over the five-tuple fields (field-wise
// FNV-1a followed by a splitmix64 avalanche; padding bytes are never hashed).
struct FlowKeyHash {
    std::size_t operator()(const FlowKey& key) const noexcept;
};

// A packet submitted to the scheduler.
//
// `id == 0` asks the scheduler to assign a unique packet id; otherwise the
// caller's id is preserved and returned in `DequeuedPacket::packet_id`.
//
// `tstamp_ns == 0` asks the scheduler to derive the legal Earliest Departure
// Time from the flow/port rates. A non-zero value is treated as a caller
// supplied EDT hint (e.g. produced by an external pacer); it is still
// validated against `Config::horizon_ns` and clamped to the current clock.
struct Packet {
    PacketId id = 0;
    FlowKey flow{};
    std::uint32_t size_bytes = 0;
    Nanoseconds tstamp_ns = 0;
};

// Tunable behaviour, mirroring the visible knobs of `tc-fq`.
struct Config {
    // Maximum allowed future lead of a legal EDT relative to the current
    // clock. Packets whose departure time lies beyond `now + horizon_ns` are
    // counted as horizon drops ("hallucinated" future timestamps).
    Nanoseconds horizon_ns = 10 * kSecondNs;

    // DRR byte quantum granted to an established ("old") flow per polling
    // turn. Mirrors tc-fq's default of 2 * interface MTU (3028 bytes on
    // standard Ethernet). Must be >= 1; values < 1 are normalised to 1.
    std::uint32_t quantum_bytes = 3028;

    // Initial byte budget granted to a freshly seen ("new") flow while it
    // stays in the strict-priority new-flow queue. A new flow that exhausts
    // this budget at a turn boundary is promoted to the old round-robin
    // queue. Mirrors tc-fq's `initial_quantum` default of 10 * MTU (15140),
    // which lets an initial congestion window (IW10) burst out without delay.
    // Sparse short flows that drain first remain "new".
    std::uint32_t initial_quantum_bytes = 15140;

    // Port-global maximum shaping rate in bytes/s. 0 disables the global cap.
    // Every flow's effective rate is `min(flow local rate, this value)`.
    RateBytesPerSecond port_max_rate_bps = 0;

    // Number of chaining hash buckets used by the five-tuple flow table
    // (tc-fq default `buckets 1024`). The value is rounded up to a power of
    // two internally.
    std::size_t hash_bucket_count = 1024;

    // Upper bound on tracked flows. 0 means unlimited.
    std::size_t max_flows = 0;

    // Global cap on queued packets. 0 means unlimited.
    std::size_t max_queued_packets = 0;

    // Sanity cap on a single packet length (mirrors fq `flow_max_pkt`).
    std::uint32_t max_packet_bytes = 64 * 1024;
};

enum class EnqueueStatus : std::uint8_t {
    Accepted = 0,
    DroppedHorizon = 1,
    DroppedInvalidPacket = 2,
    DroppedQueueLimit = 3,
    DroppedFlowLimit = 4,
};

struct EnqueueResult {
    EnqueueStatus status = EnqueueStatus::DroppedInvalidPacket;
    PacketId packet_id = 0;
    FlowId flow_id = 0;
    // The assigned legal departure timestamp for accepted packets.
    Nanoseconds edt_ns = 0;
    // Cumulative horizon drop counter after this call.
    std::uint64_t horizon_drops_total = 0;
};

// A packet handed to the embedding driver for actual transmission.
struct DequeuedPacket {
    PacketId packet_id = 0;
    FlowId flow_id = 0;
    FlowKey flow{};
    std::uint32_t size_bytes = 0;
    // Scheduler-assigned Earliest Departure Time.
    Nanoseconds edt_ns = 0;
    // Virtual clock value passed to `dequeue()` (the simulated wire time).
    Nanoseconds dequeue_ns = 0;
};

struct FlowStats {
    FlowId id = 0;
    FlowKey key{};
    // true = resident in / eligible for the old round-robin tier.
    bool established = false;
    // true = head packet is waiting in the throttle min-heap.
    bool throttled = false;
    std::size_t queued_packets = 0;
    ByteCount queued_bytes = 0;
    std::uint64_t packets_enqueued = 0;
    ByteCount bytes_enqueued = 0;
    std::uint64_t packets_sent = 0;
    ByteCount bytes_sent = 0;
    // Carried DRR deficit in bytes.
    ByteCount deficit_bytes = 0;
    RateBytesPerSecond local_rate_bps = 0;
    // Effective rate after coordinating the local rate with the port cap.
    RateBytesPerSecond effective_rate_bps = 0;
    std::uint64_t horizon_drops = 0;
};

struct SchedulerStats {
    Nanoseconds now_ns = 0;
    std::size_t flow_count = 0;
    std::size_t new_flow_count = 0;
    std::size_t old_flow_count = 0;
    std::size_t throttled_flow_count = 0;
    std::size_t queued_packets = 0;
    ByteCount queued_bytes = 0;
    std::uint64_t packets_enqueued = 0;
    ByteCount bytes_enqueued = 0;
    std::uint64_t packets_sent = 0;
    ByteCount bytes_sent = 0;
    std::uint64_t horizon_drops = 0;
    std::uint64_t invalid_drops = 0;
    std::uint64_t limit_drops = 0;
    std::uint64_t throttle_releases = 0;
    std::uint64_t rr_rotations = 0;
};

// Deterministic tc-fq EDT scheduler.
//
// Threading: a single instance is intended to be driven from one thread
// (like a Linux qdisc). External synchronization is required if shared.
class FqScheduler {
public:
    explicit FqScheduler(Config config = {});
    ~FqScheduler();

    FqScheduler(const FqScheduler&) = delete;
    FqScheduler& operator=(const FqScheduler&) = delete;
    FqScheduler(FqScheduler&&) noexcept;
    FqScheduler& operator=(FqScheduler&&) noexcept;

    const Config& config() const noexcept;
    Nanoseconds now_ns() const noexcept;

    // Monotonic virtual clock. Backwards jumps are ignored so that EDT
    // invariants can never be violated by a misbehaving driver.
    void advance_to(Nanoseconds now_ns);

    // Submit a packet using the scheduler's current clock.
    EnqueueResult enqueue(const Packet& packet);
    // Advance the clock to `now_ns` and submit the packet.
    EnqueueResult enqueue_at(const Packet& packet, Nanoseconds now_ns);

    // Configure the per-flow local pacing rate (bytes/s). A value of 0 clears
    // the override so the flow inherits the port global cap / line rate.
    // Creating the rate for an unknown key also creates the flow record.
    void set_flow_rate(const FlowKey& flow, RateBytesPerSecond bytes_per_second);
    RateBytesPerSecond flow_rate(const FlowKey& flow) const;

    // Force a new-flow record into the established old-flow polling tier
    // (used by embedders that already know a flow is long-lived).
    void promote_flow(const FlowKey& flow);

    // Move every throttled flow whose head EDT is <= `now_ns` from the
    // min-heap back to its active new/old queue. Returns the number released.
    // `dequeue()` calls this automatically; it is exposed for precise control
    // and measurement.
    std::size_t release_due(Nanoseconds now_ns);

    // Return the next transmitable packet following new-flow priority and
    // quantum deficit round-robin, or std::nullopt when no packet is legal at
    // `now_ns`. Performs all due throttle releases and DRR rotations needed.
    std::optional<DequeuedPacket> dequeue(Nanoseconds now_ns);

    // Convenience driver: repeatedly call `dequeue(now_ns)` until empty or
    // `max_packets` (0 = unlimited).
    std::vector<DequeuedPacket> drain(Nanoseconds now_ns, std::size_t max_packets = 0);

    SchedulerStats stats() const;
    std::optional<FlowStats> flow_stats(const FlowKey& flow) const;
    std::vector<FlowStats> all_flow_stats() const;

    // Number of hash buckets actually allocated (power of two).
    std::size_t hash_bucket_count() const;
    // Chain length of every hash bucket (indexed by bucket id), useful for
    // verifying five-tuple hash distribution.
    std::vector<std::size_t> hash_bucket_loads() const;

    // Drop all queued state and counters while keeping the configuration.
    void reset();

private:
    struct Impl;
    Config config_;
    std::unique_ptr<Impl> impl_;
};

} // namespace tcfq
