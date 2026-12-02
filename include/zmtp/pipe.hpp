#pragma once

#include "zmtp/types.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>

namespace zmtp {

// Deterministic splitmix64 PRNG used for reproducible fragmentation.
class Rng {
public:
    explicit Rng(std::uint64_t seed = 0x9e224f870bULL) : state_(seed) {}

    std::uint64_t next();
    // Uniform integer in [low, high] (inclusive). Requires low <= high.
    std::size_t bounded(std::size_t low, std::size_t high);

private:
    std::uint64_t state_;
};

// Controls how a byte write is split into transport chunks. The decoder under
// test must tolerate every resulting boundary.
struct ShardPolicy {
    std::uint64_t seed = 0x123456789abcdef0ULL;
    std::size_t minChunk = 1;
    std::size_t maxChunk = 64;
    bool randomize = true;

    // Every write is delivered as a single contiguous chunk.
    static ShardPolicy whole() {
        ShardPolicy policy;
        policy.randomize = false;
        policy.maxChunk = 0;
        return policy;
    }

    // Aggressive adversarial fragmentation: chunks of 1..maxChunk octets.
    static ShardPolicy adversarial(std::uint64_t seed = 0xdeadbeefULL,
                                   std::size_t maxChunk = 7) {
        ShardPolicy policy;
        policy.seed = seed;
        policy.minChunk = 1;
        policy.maxChunk = maxChunk;
        policy.randomize = true;
        return policy;
    }
};

// A pair of connected in-memory byte-stream endpoints. Writes from one side
// are (optionally) fragmented and queued as chunks on the peer; deliver() hands
// queued chunks to a sink one chunk at a time, mirroring arbitrary TCP reads.
class BytePipe {
public:
    explicit BytePipe(ShardPolicy policy = ShardPolicy::whole());

    // Fragment and enqueue bytes written by endpoint `from` (0 or 1).
    void write(int from, const Byte* data, std::size_t length);
    void write(int from, const Bytes& bytes) {
        write(from, bytes.data(), bytes.size());
    }

    // Deliver all chunks queued for endpoint `to`; the sink is invoked once per
    // chunk. Chunks are removed as delivered.
    void deliver(int to,
                 const std::function<void(const Byte*, std::size_t)>& sink);

    std::size_t queuedChunks(int to) const;
    std::size_t queuedBytes(int to) const;

    void closeSide(int side);
    bool isClosed(int side) const;
    void closeAll();

    Rng& rng() { return rng_; }

private:
    struct Endpoint {
        std::deque<Bytes> inbound;
        bool closed = false;
    };

    ShardPolicy policy_;
    Rng rng_;
    Endpoint endpoints_[2];
};

}  // namespace zmtp
