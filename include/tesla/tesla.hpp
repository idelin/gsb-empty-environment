#pragma once

#include "tesla/sha256.hpp"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace tesla {

// ---------------------------------------------------------------------------
// Protocol constants and wire format
// ---------------------------------------------------------------------------
//
// Wire layout (all multi-byte integers are big-endian):
//
//   offset  size  field
//   0       4     interval index i (uint32 BE)
//   4       4     packet sequence number seq (uint32 BE)
//   8       1     frame version (TESLA_FRAME_VERSION)
//   9       1     flags (bit 0 = FLAG_KEY_ZERO: K_{i-d} field is all zero)
//   10      1     truncated MAC length Lm (must equal Params::mac_len)
//   11      1     reserved (zero)
//   12      Lm    truncated HMAC-SHA256(K'_i, prefix[0..12) || payload)
//   12+Lm   32    disclosed chain key K_{i-d} (zeroed when i < d)
//   ...     rest  payload
//
// The authenticated "Header" is the fixed 12-byte prefix; the tag and the
// delayed disclosure key are appended after it and are not covered by the
// current-interval MAC (the disclosure key is authenticated by the chain).

constexpr uint8_t TESLA_FRAME_VERSION = 1;
constexpr uint8_t FLAG_KEY_ZERO = 0x01u;

constexpr size_t CHAIN_KEY_SIZE = SHA256_DIGEST_SIZE; // 32
constexpr size_t PREFIX_SIZE = 12;
constexpr uint8_t MIN_MAC_LEN = 1;
constexpr uint8_t MAX_MAC_LEN = 32;

// Sanity ceiling for the bootstrap chain length. The chain is stored on the
// sender and every receiver-side derivation is amortized through a cache;
// this cap also bounds any legal interval index.
constexpr uint32_t MAX_CHAIN_LENGTH = 1'000'000u;

using Key = Sha256Digest;
using Time = int64_t;

// Domain-separated one-way functions from the task specification:
//   F(K_j)  = SHA256(0x00 || K_j)   chain construction / walk-back
//   F'(K_i) = SHA256(0x01 || K_i)   per-interval MAC key derivation
Key chainF(const Key& key) noexcept;
Key chainFPrime(const Key& key) noexcept;

// Overflow-safe evaluation of the receiver safe-arrival gate:
//   now + skew_bound < T_0 + (interval + delay) * T_int
// All time arguments are non-negative; returns false on invalid inputs
// (fail-closed) and never performs overflowing arithmetic.
bool safeArrivalCondition(Time now, Time skew_bound, Time t0, Time t_int,
                          uint32_t interval, uint32_t delay) noexcept;

// ---------------------------------------------------------------------------
// Bootstrap parameters
// ---------------------------------------------------------------------------

struct Params {
    uint32_t N = 0;          // chain length; chain nodes are K_0 .. K_N, legal intervals 0..N
    Time T_int = 0;          // interval duration in caller-defined monotonic ticks (> 0)
    Time T_0 = 0;            // start time of interval 0 (>= 0)
    uint32_t d = 1;          // disclosure delay in intervals (1 <= d <= N)
    Key K0{};                // authenticated initial commitment K_0
    uint8_t mac_len = 10;    // truncated MAC length in bytes (1..32)

    // Validates every bootstrap field, including overflow of the full-chain
    // timestamp boundary T_0 + (N + d) * T_int.
    bool validate(std::string* error = nullptr) const;
};

// Local receiver policy / DoS limits (not part of the wire bootstrap).
struct ReceiverConfig {
    Time clock_skew_bound = 0;       // D_t upper bound on sender time skew (>= 0)
    uint32_t max_buffered_packets = 512;
    uint32_t max_pending_intervals = 128;
    uint32_t max_packets_per_interval = 64;
    uint32_t max_hash_steps = 256;   // cap on F iterations per disclosure jump
    uint32_t max_replay_entries = 65536; // bounded (i, seq) replay cache
};

// ---------------------------------------------------------------------------
// Frame codec
// ---------------------------------------------------------------------------

struct Frame {
    uint32_t interval = 0;
    uint32_t seq = 0;
    uint8_t version = TESLA_FRAME_VERSION;
    uint8_t flags = 0;
    uint8_t mac_len = 0;
    std::array<uint8_t, PREFIX_SIZE> prefix{}; // exact authenticated header prefix
    ByteVector tag;                            // truncated MAC
    Key disclosed_key{};                       // K_{i-d} (zeros when FLAG_KEY_ZERO)
    bool key_zero = false;
    ByteVector payload;
};

struct DecodeResult {
    bool ok = false;
    Frame frame;
    std::string error;
};

DecodeResult decodeFrame(const uint8_t* wire, size_t length);
DecodeResult decodeFrame(const ByteVector& wire);

ByteVector encodePrefix(uint32_t interval, uint32_t seq, uint8_t flags,
                        uint8_t mac_len);
ByteVector encodeFrame(uint32_t interval, uint32_t seq, uint8_t flags,
                       uint8_t mac_len, const ByteVector& tag,
                       const Key& disclosed_key, const ByteVector& payload);

// Build the truncated tag for the given MAC key over prefix || payload.
ByteVector computeTag(const Key& mac_key, const uint8_t* prefix,
                       size_t prefix_length, const uint8_t* payload,
                       size_t payload_length, uint8_t mac_len);
bool verifyFrameTag(const Frame& frame, const Key& mac_key);

// ---------------------------------------------------------------------------
// Key chain and sender
// ---------------------------------------------------------------------------

// Owns the full chain K_0..K_N. Construct with KeyChain::build (explicit
// terminal seed K_N, deterministic for tests) or KeyChain::buildRandom.
class KeyChain {
public:
    static KeyChain build(uint32_t N, const Key& terminal_seed);
    static KeyChain buildRandom(uint32_t N);

    uint32_t length() const { return static_cast<uint32_t>(keys_.size() - 1); }
    const Key& key(uint32_t index) const; // K_index, 0 <= index <= N
    Key macKey(uint32_t interval) const; // K'_i = F'(K_i)
    const std::vector<Key>& keys() const { return keys_; }

private:
    std::vector<Key> keys_;
};

class Sender {
public:
    // Throws std::invalid_argument if params are invalid or params.K0 does
    // not match chain.key(0).
    Sender(Params params, KeyChain chain);

    const Params& params() const { return params_; }
    const KeyChain& chain() const { return chain_; }

    // Seal one packet. Throws std::out_of_range when interval > params.N.
    ByteVector seal(uint32_t interval, uint32_t seq,
                    const uint8_t* payload, size_t payload_length) const;
    ByteVector seal(uint32_t interval, uint32_t seq,
                    const ByteVector& payload) const;
    ByteVector seal(uint32_t interval, uint32_t seq,
                    const std::string& payload) const;

private:
    Params params_;
    KeyChain chain_;
};

// ---------------------------------------------------------------------------
// Receiver state machine
// ---------------------------------------------------------------------------

enum class PacketVerdict {
    Authenticated, // incoming packet's MAC verified immediately
    Staged,        // passed safety gate; key not yet disclosed, buffered
    Dropped        // rejected; reason in ProcessReport::reason
};

enum class DropReason {
    None,
    MalformedFrame,          // bad length/version/structure
    MacLengthMismatch,       // frame mac_len != bootstrap mac_len
    UnsafeArrivalTime,       // safe-arrival gate failed (boundary equality included)
    IntervalOutOfRange,      // i > N (or other illegal interval)
    DisclosureFieldInvalid,  // zero-key flag/field inconsistent with i < d
    DuplicateReplay,         // repeated (i, seq)
    BufferFull,              // total packet cap reached
    PendingIntervalsFull,    // distinct pending interval cap reached
    IntervalBufferFull,      // per-interval packet cap reached
    DisclosureJumpTooLarge,  // claimed jump exceeds max_hash_steps (no big loop)
    DisclosureChainMismatch, // F^step(K_{i-d}) never reaches K_latest_verified
    MacMismatch              // immediate MAC verification failed
};

const char* dropReasonName(DropReason reason) noexcept;
const char* verdictName(PacketVerdict verdict) noexcept;

struct AuthenticatedMessage {
    uint32_t interval = 0;
    uint32_t seq = 0;
    ByteVector payload;
};

struct TamperedPacket {
    uint32_t interval = 0;
    uint32_t seq = 0;
};

struct ProcessReport {
    PacketVerdict verdict = PacketVerdict::Dropped;
    DropReason reason = DropReason::None;
    std::string detail;

    // Packets already in the buffer whose MACs were verified during the
    // retroactive sweep triggered by this call's disclosure.
    std::vector<AuthenticatedMessage> bulk_authenticated;
    // Buffered packets whose truncated MAC failed during the sweep.
    std::vector<TamperedPacket> bulk_tampered;

    size_t buffered_count = 0;
    size_t buffered_intervals = 0;
    uint32_t anchor_index = 0; // latest verified chain node index
    uint32_t anchor_steps = 0; // F iterations used by this call's jump check
};

struct ReceiverStats {
    uint64_t frames_received = 0;
    uint64_t authenticated_inline = 0;
    uint64_t bulk_authenticated = 0;
    uint64_t staged = 0;
    uint64_t mac_tampered = 0;
    uint64_t chain_jumps = 0;
    uint64_t drops_unsafe_time = 0;
    uint64_t drops_duplicate = 0;
    uint64_t drops_bad_interval = 0;
    uint64_t drops_malformed = 0;
    uint64_t drops_capacity = 0;
    uint64_t drops_disclosure = 0;
};

class Receiver {
public:
    // Throws std::invalid_argument when params/config are invalid.
    Receiver(Params params, ReceiverConfig config = ReceiverConfig{});

    const Params& params() const { return params_; }
    const ReceiverConfig& config() const { return config_; }
    const ReceiverStats& stats() const { return stats_; }

    // Update the clock-skew upper bound D_t after a fresh direct sync.
    // Throws std::invalid_argument when skew_bound is negative.
    void setClockSkewBound(Time skew_bound);

    // Process one complete wire frame observed at local monotonic time now.
    ProcessReport process(const uint8_t* wire, size_t length, Time now);
    ProcessReport process(const ByteVector& wire, Time now);

    size_t bufferedCount() const;
    size_t bufferedIntervalCount() const;
    uint32_t anchorIndex() const { return anchor_index_; }
    const Key& anchorKey() const { return anchor_key_; }

private:
    struct BufferedPacket {
        uint32_t seq = 0;
        std::array<uint8_t, PREFIX_SIZE> prefix{};
        ByteVector tag;
        ByteVector payload;
    };

    ProcessReport complete(ProcessReport report, PacketVerdict verdict,
                            DropReason reason, std::string detail);
    void sweepUpTo(uint32_t up_to, const Key& key_at_up_to, ProcessReport& report);
    Key deriveKeyDown(uint32_t from_index, const Key& from_key,
                       uint32_t to_index);
    void evictReplayCache();

    Params params_;
    ReceiverConfig config_;
    ReceiverStats stats_;

    Key anchor_key_{};
    uint32_t anchor_index_ = 0;

    // interval -> staged packets (map keys are sorted interval indices).
    std::map<uint32_t, std::vector<BufferedPacket>> buffer_;

    // Cache of chain nodes already derived/verified (index -> K_index).
    std::map<uint32_t, Key> key_cache_;

    // Bounded replay cache keyed by (interval << 32) | seq, ordered by id.
    std::set<uint64_t> seen_ids_;
};

} // namespace tesla
