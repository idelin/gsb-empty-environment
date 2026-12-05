#include "tesla/tesla.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <random>
#include <stdexcept>
#include <utility>

namespace tesla {

namespace {

void putBe32(uint8_t* target, uint32_t value) noexcept {
    target[0] = static_cast<uint8_t>((value >> 24) & 0xffu);
    target[1] = static_cast<uint8_t>((value >> 16) & 0xffu);
    target[2] = static_cast<uint8_t>((value >> 8) & 0xffu);
    target[3] = static_cast<uint8_t>(value & 0xffu);
}

uint32_t getBe32(const uint8_t* source) noexcept {
    return (static_cast<uint32_t>(source[0]) << 24) |
           (static_cast<uint32_t>(source[1]) << 16) |
           (static_cast<uint32_t>(source[2]) << 8) |
           static_cast<uint32_t>(source[3]);
}

Key domainHash(uint8_t domain_byte, const Key& key) noexcept {
    uint8_t material[1 + CHAIN_KEY_SIZE];
    material[0] = domain_byte;
    std::memcpy(material + 1, key.data(), CHAIN_KEY_SIZE);
    return Sha256::hash(material, sizeof(material));
}

bool keyIsAllZero(const Key& key) noexcept {
    for (uint8_t byte : key) {
        if (byte != 0) {
            return false;
        }
    }
    return true;
}

uint64_t packetId(uint32_t interval, uint32_t seq) noexcept {
    return (static_cast<uint64_t>(interval) << 32) |
           static_cast<uint64_t>(seq);
}

} // namespace

// ---------------------------------------------------------------------------
// Domain-separated chain functions and safe time arithmetic
// ---------------------------------------------------------------------------

Key chainF(const Key& key) noexcept {
    return domainHash(0x00u, key);
}

Key chainFPrime(const Key& key) noexcept {
    return domainHash(0x01u, key);
}

bool safeArrivalCondition(Time now, Time skew_bound, Time t0, Time t_int,
                          uint32_t interval, uint32_t delay) noexcept {
    if (now < 0 || skew_bound < 0 || t0 < 0 || t_int <= 0 || delay == 0) {
        return false; // fail-closed on invalid inputs
    }

    // left = now + D_t; each operand is int64 non-negative, so the sum is at
    // most 2^64 - 2 and fits uint64_t without wrapping.
    const uint64_t left = static_cast<uint64_t>(now) +
                          static_cast<uint64_t>(skew_bound);
    const uint64_t steps = static_cast<uint64_t>(interval) +
                           static_cast<uint64_t>(delay);
    const uint64_t interval_duration = static_cast<uint64_t>(t_int);
    const uint64_t uint64_max = std::numeric_limits<uint64_t>::max();

    uint64_t product = 0;
    bool overflow = false;
    if (steps != 0 && interval_duration > uint64_max / steps) {
        overflow = true;
    } else {
        product = steps * interval_duration;
    }

    uint64_t boundary = 0;
    if (!overflow) {
        const uint64_t start = static_cast<uint64_t>(t0);
        if (product > uint64_max - start) {
            overflow = true;
        } else {
            boundary = start + product;
        }
    }

    // If T_0 + (i+d)*T_int exceeds uint64 range it is strictly larger than
    // any representable left side; the strict gate then holds.
    if (overflow) {
        return true;
    }
    return left < boundary;
}

// ---------------------------------------------------------------------------
// Parameters
// ---------------------------------------------------------------------------

bool Params::validate(std::string* error) const {
    auto fail = [error](const char* message) -> bool {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };

    if (N < 1) {
        return fail("chain length N must be >= 1");
    }
    if (N > MAX_CHAIN_LENGTH) {
        return fail("chain length N exceeds MAX_CHAIN_LENGTH");
    }
    if (T_int <= 0) {
        return fail("T_int must be > 0");
    }
    if (T_0 < 0) {
        return fail("T_0 must be >= 0");
    }
    if (d < 1) {
        return fail("disclosure delay d must be >= 1");
    }
    if (d > N) {
        return fail("disclosure delay d must be <= N");
    }
    if (mac_len < MIN_MAC_LEN || mac_len > MAX_MAC_LEN) {
        return fail("mac_len must be in [1, 32]");
    }

    // Reject timestamp arithmetic that cannot be represented in the int64
    // Time domain for the whole chain: boundary(N) = T_0 + (N + d) * T_int.
    const uint64_t steps = static_cast<uint64_t>(N) + static_cast<uint64_t>(d);
    const uint64_t duration = static_cast<uint64_t>(T_int);
    const uint64_t int64_max =
        static_cast<uint64_t>(std::numeric_limits<Time>::max());
    const uint64_t start = static_cast<uint64_t>(T_0); // T_0 >= 0
    if (start > int64_max) {
        return fail("T_0 is outside the int64 time domain");
    }
    if (duration > int64_max / steps) {
        return fail("timestamp boundary product overflows int64");
    }
    const uint64_t product = steps * duration;
    if (product > int64_max - start) {
        return fail("timestamp boundary T_0 + (N+d)*T_int overflows int64");
    }
    return true;
}

// ---------------------------------------------------------------------------
// Frame codec
// ---------------------------------------------------------------------------

ByteVector encodePrefix(uint32_t interval, uint32_t seq, uint8_t flags,
                        uint8_t mac_len) {
    ByteVector prefix(PREFIX_SIZE, 0);
    putBe32(prefix.data(), interval);
    putBe32(prefix.data() + 4, seq);
    prefix[8] = TESLA_FRAME_VERSION;
    prefix[9] = flags;
    prefix[10] = mac_len;
    prefix[11] = 0;
    return prefix;
}

ByteVector encodeFrame(uint32_t interval, uint32_t seq, uint8_t flags,
                       uint8_t mac_len, const ByteVector& tag,
                       const Key& disclosed_key, const ByteVector& payload) {
    ByteVector prefix = encodePrefix(interval, seq, flags, mac_len);
    ByteVector wire;
    wire.reserve(prefix.size() + tag.size() + CHAIN_KEY_SIZE + payload.size());
    wire.insert(wire.end(), prefix.begin(), prefix.end());
    wire.insert(wire.end(), tag.begin(), tag.end());
    wire.insert(wire.end(), disclosed_key.begin(), disclosed_key.end());
    wire.insert(wire.end(), payload.begin(), payload.end());
    return wire;
}

DecodeResult decodeFrame(const uint8_t* wire, size_t length) {
    DecodeResult result;
    if (wire == nullptr || length < PREFIX_SIZE) {
        result.error = "frame shorter than fixed prefix";
        return result;
    }

    Frame frame;
    std::memcpy(frame.prefix.data(), wire, PREFIX_SIZE);
    frame.interval = getBe32(wire);
    frame.seq = getBe32(wire + 4);
    frame.version = wire[8];
    frame.flags = wire[9];
    frame.mac_len = wire[10];

    if (frame.version != TESLA_FRAME_VERSION) {
        result.error = "unsupported frame version";
        return result;
    }
    if (frame.mac_len < MIN_MAC_LEN || frame.mac_len > MAX_MAC_LEN) {
        result.error = "mac_len outside [1, 32]";
        return result;
    }

    const size_t header_size = PREFIX_SIZE + frame.mac_len + CHAIN_KEY_SIZE;
    if (length < header_size) {
        result.error = "truncated authentication header";
        return result;
    }

    size_t offset = PREFIX_SIZE;
    frame.tag.assign(wire + offset, wire + offset + frame.mac_len);
    offset += frame.mac_len;
    std::memcpy(frame.disclosed_key.data(), wire + offset, CHAIN_KEY_SIZE);
    offset += CHAIN_KEY_SIZE;
    frame.payload.assign(wire + offset, wire + length);
    frame.key_zero = (frame.flags & FLAG_KEY_ZERO) != 0;

    result.ok = true;
    result.frame = std::move(frame);
    return result;
}

DecodeResult decodeFrame(const ByteVector& wire) {
    return decodeFrame(wire.data(), wire.size());
}

ByteVector computeTag(const Key& mac_key, const uint8_t* prefix,
                       size_t prefix_length, const uint8_t* payload,
                       size_t payload_length, uint8_t mac_len) {
    if (mac_len == 0 || mac_len > MAX_MAC_LEN) {
        return {};
    }
    ByteVector message;
    message.reserve(prefix_length + payload_length);
    if (prefix_length > 0 && prefix != nullptr) {
        message.insert(message.end(), prefix, prefix + prefix_length);
    }
    if (payload_length > 0 && payload != nullptr) {
        message.insert(message.end(), payload, payload + payload_length);
    }
    Sha256Digest full = hmacSha256(mac_key, message.data(), message.size());
    return ByteVector(full.begin(),
                      full.begin() + static_cast<std::ptrdiff_t>(mac_len));
}

bool verifyFrameTag(const Frame& frame, const Key& mac_key) {
    if (frame.tag.size() != frame.mac_len || frame.mac_len == 0) {
        return false;
    }
    ByteVector expected = computeTag(
        mac_key, frame.prefix.data(), frame.prefix.size(),
        frame.payload.data(), frame.payload.size(), frame.mac_len);
    if (expected.size() != frame.tag.size()) {
        return false;
    }
    return constantTimeEquals(expected.data(), frame.tag.data(), expected.size());
}

// ---------------------------------------------------------------------------
// Key chain and sender
// ---------------------------------------------------------------------------

KeyChain KeyChain::build(uint32_t N, const Key& terminal_seed) {
    KeyChain chain;
    chain.keys_.assign(static_cast<size_t>(N) + 1, Key{});
    chain.keys_[N] = terminal_seed;
    for (uint32_t index = N; index > 0; --index) {
        chain.keys_[index - 1] = chainF(chain.keys_[index]);
    }
    return chain;
}

KeyChain KeyChain::buildRandom(uint32_t N) {
    Key seed{};
    std::random_device random_device;
    std::mt19937_64 rng(
        static_cast<uint64_t>(random_device()) ^
        (static_cast<uint64_t>(random_device()) << 32));
    for (uint8_t& byte : seed) {
        byte = static_cast<uint8_t>(rng() & 0xffu);
    }
    return build(N, seed);
}

const Key& KeyChain::key(uint32_t index) const {
    if (index > length()) {
        throw std::out_of_range("KeyChain index out of range");
    }
    return keys_[index];
}

Key KeyChain::macKey(uint32_t interval) const {
    return chainFPrime(key(interval));
}

Sender::Sender(Params params, KeyChain chain)
    : params_(std::move(params)), chain_(std::move(chain)) {
    std::string error;
    if (!params_.validate(&error)) {
        throw std::invalid_argument("TESLA Sender invalid params: " + error);
    }
    if (chain_.length() != params_.N) {
        throw std::invalid_argument("TESLA Sender chain length does not match params.N");
    }
    if (chain_.key(0) != params_.K0) {
        throw std::invalid_argument("TESLA Sender K0 commitment does not match chain K_0");
    }
}

ByteVector Sender::seal(uint32_t interval, uint32_t seq,
                         const uint8_t* payload, size_t payload_length) const {
    if (interval > params_.N) {
        throw std::out_of_range("Sender interval exceeds chain length N");
    }

    uint8_t flags = 0;
    Key disclosed_key{};
    if (interval < params_.d) {
        flags |= FLAG_KEY_ZERO;
        disclosed_key.fill(0);
    } else {
        disclosed_key = chain_.key(interval - params_.d);
    }

    const Key mac_key = chain_.macKey(interval);
    ByteVector prefix = encodePrefix(interval, seq, flags, params_.mac_len);
    ByteVector tag = computeTag(mac_key, prefix.data(), prefix.size(),
                                 payload, payload_length, params_.mac_len);
    ByteVector payload_vector;
    if (payload != nullptr && payload_length > 0) {
        payload_vector.assign(payload, payload + payload_length);
    }
    return encodeFrame(interval, seq, flags, params_.mac_len, tag,
                       disclosed_key, payload_vector);
}

ByteVector Sender::seal(uint32_t interval, uint32_t seq,
                         const ByteVector& payload) const {
    return seal(interval, seq, payload.data(), payload.size());
}

ByteVector Sender::seal(uint32_t interval, uint32_t seq,
                         const std::string& payload) const {
    return seal(interval, seq,
                reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
}

// ---------------------------------------------------------------------------
// Receiver
// ---------------------------------------------------------------------------

Receiver::Receiver(Params params, ReceiverConfig config)
    : params_(std::move(params)), config_(std::move(config)) {
    std::string error;
    if (!params_.validate(&error)) {
        throw std::invalid_argument("TESLA Receiver invalid params: " + error);
    }
    if (config_.clock_skew_bound < 0) {
        throw std::invalid_argument("clock_skew_bound D_t must be >= 0");
    }
    if (config_.max_buffered_packets == 0 ||
        config_.max_pending_intervals == 0 ||
        config_.max_packets_per_interval == 0 ||
        config_.max_hash_steps == 0 ||
        config_.max_replay_entries == 0) {
        throw std::invalid_argument("ReceiverConfig limits must all be >= 1");
    }
    anchor_key_ = params_.K0;
    anchor_index_ = 0;
    key_cache_[0] = params_.K0;
}

void Receiver::setClockSkewBound(Time skew_bound) {
    if (skew_bound < 0) {
        throw std::invalid_argument("clock_skew_bound D_t must be >= 0");
    }
    config_.clock_skew_bound = skew_bound;
}

size_t Receiver::bufferedCount() const {
    size_t total = 0;
    for (const auto& entry : buffer_) {
        total += entry.second.size();
    }
    return total;
}

size_t Receiver::bufferedIntervalCount() const {
    return buffer_.size();
}

ProcessReport Receiver::complete(ProcessReport report, PacketVerdict verdict,
                                  DropReason reason, std::string detail) {
    report.verdict = verdict;
    report.reason = reason;
    report.detail = std::move(detail);
    report.buffered_count = bufferedCount();
    report.buffered_intervals = buffer_.size();
    report.anchor_index = anchor_index_;
    return report;
}

Key Receiver::deriveKeyDown(uint32_t from_index, const Key& from_key,
                              uint32_t to_index) {
    if (to_index > from_index) {
        throw std::logic_error("deriveKeyDown requires to_index <= from_index");
    }
    Key current = from_key;
    uint32_t index = from_index;
    while (index > to_index) {
        current = chainF(current);
        --index;
        key_cache_[index] = current;
    }
    key_cache_[to_index] = current;
    return current;
}

void Receiver::evictReplayCache() {
    while (seen_ids_.size() > config_.max_replay_entries) {
        seen_ids_.erase(seen_ids_.begin());
    }
}

// Verify every buffered packet whose interval is <= up_to, walking the chain
// backwards from the authenticated key K_{up_to}. All such interval entries
// are removed regardless of MAC outcome (authenticated delivered, bad MAC
// reported as tampered).
void Receiver::sweepUpTo(uint32_t up_to, const Key& key_at_up_to,
                          ProcessReport& report) {
    Key current = key_at_up_to;
    int64_t index = static_cast<int64_t>(up_to);

    auto upper = buffer_.upper_bound(up_to);
    for (auto reverse_it = std::make_reverse_iterator(upper);
         reverse_it != buffer_.rend(); ++reverse_it) {
        const uint32_t interval = reverse_it->first;
        while (index > static_cast<int64_t>(interval)) {
            current = chainF(current);
            --index;
            key_cache_[static_cast<uint32_t>(index)] = current;
        }
        const Key mac_key = chainFPrime(current);

        for (const BufferedPacket& packet : reverse_it->second) {
            ByteVector expected = computeTag(
                mac_key, packet.prefix.data(), packet.prefix.size(),
                packet.payload.data(), packet.payload.size(), params_.mac_len);
            bool matches = expected.size() == packet.tag.size() &&
                            constantTimeEquals(expected.data(), packet.tag.data(),
                                               expected.size());
            if (matches) {
                report.bulk_authenticated.push_back(
                    AuthenticatedMessage{interval, packet.seq, packet.payload});
                ++stats_.bulk_authenticated;
            } else {
                report.bulk_tampered.push_back(TamperedPacket{interval, packet.seq});
                ++stats_.mac_tampered;
            }
        }
    }

    buffer_.erase(buffer_.begin(), buffer_.upper_bound(up_to));
}

ProcessReport Receiver::process(const uint8_t* wire, size_t length, Time now) {
    ++stats_.frames_received;
    ProcessReport report;
    report.anchor_index = anchor_index_;

    auto decode = decodeFrame(wire, length);
    if (!decode.ok) {
        ++stats_.drops_malformed;
        return complete(std::move(report), PacketVerdict::Dropped,
                        DropReason::MalformedFrame, decode.error);
    }
    Frame frame = std::move(decode.frame);

    if (frame.mac_len != params_.mac_len) {
        ++stats_.drops_malformed;
        return complete(std::move(report), PacketVerdict::Dropped,
                        DropReason::MacLengthMismatch,
                        "frame mac_len does not match bootstrap mac_len");
    }

    // 1) Mandatory safe-arrival gate, before any buffering or crypto trust.
    if (now < 0 ||
        !safeArrivalCondition(now, config_.clock_skew_bound, params_.T_0,
                              params_.T_int, frame.interval, params_.d)) {
        ++stats_.drops_unsafe_time;
        return complete(std::move(report), PacketVerdict::Dropped,
                        DropReason::UnsafeArrivalTime,
                        "safe arrival condition t_r + D_t < T_0 + (i+d)*T_int failed");
    }

    // 2) Chain range boundary.
    if (frame.interval > params_.N) {
        ++stats_.drops_bad_interval;
        return complete(std::move(report), PacketVerdict::Dropped,
                        DropReason::IntervalOutOfRange,
                        "interval index exceeds chain length N");
    }

    // 3) Disclosure field consistency with the i < d zero-key rule.
    const bool key_all_zero = keyIsAllZero(frame.disclosed_key);
    if (frame.interval < params_.d) {
        if ((frame.flags & FLAG_KEY_ZERO) == 0 || !key_all_zero) {
            ++stats_.drops_malformed;
            return complete(std::move(report), PacketVerdict::Dropped,
                            DropReason::DisclosureFieldInvalid,
                            "i < d requires FLAG_KEY_ZERO and an all-zero key field");
        }
    } else if ((frame.flags & FLAG_KEY_ZERO) != 0 || key_all_zero) {
        ++stats_.drops_malformed;
        return complete(std::move(report), PacketVerdict::Dropped,
                        DropReason::DisclosureFieldInvalid,
                        "i >= d requires a non-zero disclosed key without FLAG_KEY_ZERO");
    }

    // 4) Replay protection on (interval, seq).
    const uint64_t id = packetId(frame.interval, frame.seq);
    if (seen_ids_.find(id) != seen_ids_.end()) {
        ++stats_.drops_duplicate;
        return complete(std::move(report), PacketVerdict::Dropped,
                        DropReason::DuplicateReplay,
                        "duplicate (interval, seq) packet");
    }

    // 5) Delayed key disclosure verification and retroactive buffer sweep.
    if (frame.interval >= params_.d) {
        const uint32_t disclosed_index = frame.interval - params_.d;

        if (disclosed_index > anchor_index_) {
            const uint32_t claimed_jump = disclosed_index - anchor_index_;
            if (claimed_jump > config_.max_hash_steps) {
                ++stats_.drops_disclosure;
                return complete(std::move(report), PacketVerdict::Dropped,
                                DropReason::DisclosureJumpTooLarge,
                                "disclosure jump exceeds max_hash_steps");
            }

            Key current = frame.disclosed_key;
            bool chain_matches = false;
            uint32_t steps_used = 0;
            for (uint32_t step = 1; step <= claimed_jump; ++step) {
                current = chainF(current);
                ++steps_used;
                if (constantTimeEquals(current.data(), anchor_key_.data(),
                                       CHAIN_KEY_SIZE)) {
                    chain_matches = true;
                    break;
                }
            }
            report.anchor_steps = steps_used;

            if (!chain_matches) {
                ++stats_.drops_disclosure;
                return complete(std::move(report), PacketVerdict::Dropped,
                                DropReason::DisclosureChainMismatch,
                                "disclosed key does not hash back to K_latest_verified");
            }

            anchor_key_ = frame.disclosed_key;
            anchor_index_ = disclosed_index;
            key_cache_[anchor_index_] = anchor_key_;
            ++stats_.chain_jumps;

            sweepUpTo(disclosed_index, anchor_key_, report);
        } else if (disclosed_index == anchor_index_) {
            // A repeat presentation of the current anchor (e.g. K_0 carried
            // by interval d). Sweep with the trusted anchor key; the buffer
            // invariant makes this a no-op in the steady state.
            sweepUpTo(anchor_index_, anchor_key_, report);
        }
        // disclosed_index < anchor_index_: nothing in the buffer can be at
        // or below that index (every earlier sweep cleared it).
    }

    // 6) Disposition of the incoming packet itself.
    if (frame.interval <= anchor_index_) {
        // Its chain key is already reachable from the verified anchor.
        Key mac_source;
        auto cached = key_cache_.find(frame.interval);
        if (cached != key_cache_.end()) {
            mac_source = cached->second;
        } else {
            mac_source = deriveKeyDown(anchor_index_, anchor_key_, frame.interval);
        }
        const Key mac_key = chainFPrime(mac_source);

        seen_ids_.insert(id);
        evictReplayCache();

        if (verifyFrameTag(frame, mac_key)) {
            ++stats_.authenticated_inline;
            return complete(std::move(report), PacketVerdict::Authenticated,
                            DropReason::None, "");
        }
        ++stats_.mac_tampered;
        return complete(std::move(report), PacketVerdict::Dropped,
                        DropReason::MacMismatch,
                        "truncated MAC verification failed");
    }

    // The interval key K_i is still secret: safely stage the packet.
    auto interval_entry = buffer_.find(frame.interval);
    const size_t packets_in_interval =
        interval_entry == buffer_.end() ? 0 : interval_entry->second.size();
    if (packets_in_interval >= config_.max_packets_per_interval) {
        ++stats_.drops_capacity;
        return complete(std::move(report), PacketVerdict::Dropped,
                        DropReason::IntervalBufferFull,
                        "per-interval buffer cap reached");
    }
    if (interval_entry == buffer_.end() &&
        buffer_.size() >= config_.max_pending_intervals) {
        ++stats_.drops_capacity;
        return complete(std::move(report), PacketVerdict::Dropped,
                        DropReason::PendingIntervalsFull,
                        "pending interval count cap reached");
    }
    if (bufferedCount() >= config_.max_buffered_packets) {
        ++stats_.drops_capacity;
        return complete(std::move(report), PacketVerdict::Dropped,
                        DropReason::BufferFull,
                        "total buffer packet cap reached");
    }

    BufferedPacket buffered;
    buffered.seq = frame.seq;
    buffered.prefix = frame.prefix;
    buffered.tag = std::move(frame.tag);
    buffered.payload = std::move(frame.payload);
    buffer_[frame.interval].push_back(std::move(buffered));

    seen_ids_.insert(id);
    evictReplayCache();
    ++stats_.staged;
    return complete(std::move(report), PacketVerdict::Staged,
                    DropReason::None, "");
}

ProcessReport Receiver::process(const ByteVector& wire, Time now) {
    return process(wire.data(), wire.size(), now);
}

const char* dropReasonName(DropReason reason) noexcept {
    switch (reason) {
    case DropReason::None: return "None";
    case DropReason::MalformedFrame: return "MalformedFrame";
    case DropReason::MacLengthMismatch: return "MacLengthMismatch";
    case DropReason::UnsafeArrivalTime: return "UnsafeArrivalTime";
    case DropReason::IntervalOutOfRange: return "IntervalOutOfRange";
    case DropReason::DisclosureFieldInvalid: return "DisclosureFieldInvalid";
    case DropReason::DuplicateReplay: return "DuplicateReplay";
    case DropReason::BufferFull: return "BufferFull";
    case DropReason::PendingIntervalsFull: return "PendingIntervalsFull";
    case DropReason::IntervalBufferFull: return "IntervalBufferFull";
    case DropReason::DisclosureJumpTooLarge: return "DisclosureJumpTooLarge";
    case DropReason::DisclosureChainMismatch: return "DisclosureChainMismatch";
    case DropReason::MacMismatch: return "MacMismatch";
    }
    return "Unknown";
}

const char* verdictName(PacketVerdict verdict) noexcept {
    switch (verdict) {
    case PacketVerdict::Authenticated: return "Authenticated";
    case PacketVerdict::Staged: return "Staged";
    case PacketVerdict::Dropped: return "Dropped";
    }
    return "Unknown";
}

} // namespace tesla
