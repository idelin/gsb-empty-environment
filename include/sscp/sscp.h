#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace sscp {

// ---------------------------------------------------------------------------
// Wire constants for the SSCP (IEEE 1711.2 style) binary frame.
//
// Frame layout, all multi-byte integers big endian:
//   offset  size  field
//   0       2     sync word (0x17 0x11)
//   2       1     protocol version (1)
//   3       1     flags (4 policy flags + 4 reserved-zero bits)
//   4       2     session id
//   6       2     key id
//   8       4     sequence number
//   12      2     payload length
//   14      16    GCM authentication tag
//   30      N     payload (N == payload length)
// Total fixed header size: 30 bytes.
// ---------------------------------------------------------------------------
constexpr std::uint16_t SYNC_WORD = 0x1711;
constexpr std::uint8_t PROTOCOL_VERSION = 1;
constexpr std::size_t HEADER_SIZE = 30;
constexpr std::size_t TAG_SIZE = 16;
constexpr std::size_t IV_SIZE = 12;
constexpr std::size_t KEY_SIZE = 16;
constexpr std::size_t CHALLENGE_SIZE = 16;
constexpr std::size_t HMAC_SIZE = 32;
constexpr std::size_t MAX_16 = 0xFFFF;
constexpr std::uint32_t SEQ_MAX = 0xFFFFFFFFu; // exhausted value, never usable

// Flag byte bit masks. The low nibble is reserved and must be zero.
constexpr std::uint8_t FLAG_ENCRYPT = 0x80;
constexpr std::uint8_t FLAG_AUTH_ONLY = 0x40;
constexpr std::uint8_t FLAG_KEY_UPDATE = 0x20;
constexpr std::uint8_t FLAG_FRAGMENT = 0x10;
constexpr std::uint8_t FLAG_RESERVED_MASK = 0x0F;
constexpr std::uint8_t FLAG_POLICY_MASK = 0xF0;

// Inner control opcodes carried as the first payload byte (after GCM
// protection, except for the plaintext client hello).
enum : std::uint8_t {
    OP_DATA = 0x00,
    OP_CLIENT_HELLO = 0x01,
    OP_SERVER_HELLO = 0x02,
    OP_FINISHED = 0x03,
    OP_KEY_UPDATE = 0x04,
    OP_KEY_UPDATE_ACK = 0x05
};

// Result codes. Every rejection path has a distinct code so the host driver
// can log attacks precisely.
enum class Status {
    OK = 0,
    OK_FRAGMENT_PENDING,   // fragment accepted, message not yet complete
    OK_HANDSHAKE_RESPONSE, // process() emitted a response frame
    OK_KEY_UPDATE_EMITTED, // rotation produced an outbound control frame

    BAD_STATE,
    BAD_ARGUMENT,
    BAD_SYNC,
    BAD_VERSION,
    BAD_RESERVED_BITS,
    BAD_FLAGS,
    BAD_LENGTH,
    BAD_TRUNCATED_FRAME,
    BAD_PAYLOAD_TOO_LARGE,   // fragment / reassembly bomb
    BAD_FRAGMENT_OVERLAP,    // overlapping bytes disagree
    BAD_FRAGMENT_RANGE,      // fragment offset/length out of range
    REASSEMBLY_TIMEOUT,
    UNKNOWN_SESSION,
    UNKNOWN_KEY_ID,
    REPLAY_DETECTED,
    SEQUENCE_EXHAUSTED,
    TAG_MISMATCH,            // includes cross-direction reflection
    HANDSHAKE_FAILED,
    DOWNGRADE_DETECTED,      // ENCRYPT -> AUTH_ONLY policy violation
    REFLECTED_DIRECTION,
    RNG_FAILURE,
    BUFFER_TOO_SMALL,
    INTERNAL_ERROR
};

const char* status_name(Status s) noexcept;

// ---------------------------------------------------------------------------
// Injectable entropy and time sources, so the library stays free of OS
// dependencies and is deterministic in unit tests.
// ---------------------------------------------------------------------------
class IRng {
public:
    virtual ~IRng() = default;
    // Fills out with cryptographically usable bytes; returns false on failure.
    virtual bool random(std::uint8_t* out, std::size_t n) = 0;
};

class IClock {
public:
    virtual ~IClock() = default;
    // Monotonic milliseconds.
    virtual std::uint64_t now_ms() const = 0;
};

// Default entropy source: std::random_device seeded CSPRNG-style mix.
class DefaultRng : public IRng {
public:
    bool random(std::uint8_t* out, std::size_t n) override;
};

// Default monotonic clock backed by std::chrono::steady_clock.
class SteadyClock : public IClock {
public:
    std::uint64_t now_ms() const override;
};

struct SessionConfig {
    std::vector<std::uint8_t> psk;        // pre-shared key, 16..32 bytes
    std::uint16_t session_id = 0;         // negotiated/assigned session id
    bool initiator = true;                // client vs. server role
    bool allow_auth_only = false;         // reject AUTH_ONLY by default
    std::size_t max_frame_payload = 1024; // max encrypted payload per frame
    std::size_t max_message_size = 65535; // reassembly cap (bomb guard)
    std::size_t max_fragments = 256;
    std::uint32_t rekey_window_frames = 32; // old key valid for N frames
    std::uint32_t reassembly_timeout_ms = 5000;
    std::uint16_t max_payload_length = MAX_16;
};

// Outbound frame sink. The library never owns transport buffers.
using FrameSink = std::function<void(const std::uint8_t* data, std::size_t n)>;

// Reassembled, authenticated plaintext delivery.
using MessageCallback =
    std::function<void(const std::uint8_t* data, std::size_t n)>;

class SessionImpl;

// ---------------------------------------------------------------------------
// Session: full SSCP state machine, key lifecycle, fragmentation.
// ---------------------------------------------------------------------------
class Session {
public:
 explicit Session(const SessionConfig& cfg,
                  IRng* rng = nullptr,
                  IClock* clock = nullptr);
 ~Session();

 Session(const Session&) = delete;
 Session& operator=(const Session&) = delete;

 // Handshake. Initiator emits CLIENT_HELLO; the response drives the rest.
 Status start_handshake(const FrameSink& sink);

 // Feed one complete wire frame (e.g. output of StreamDecoder). Control
 // frames may generate responses through sink; data is delivered via cb.
 Status process_frame(const std::uint8_t* frame, std::size_t n,
                      const FrameSink& sink, const MessageCallback& cb);

 // Encrypt and send an application message, fragmenting transparently.
 Status send(const std::uint8_t* data, std::size_t n,
             const FrameSink& sink);

 // Initiate a bidirectional key update under the current key.
 Status rotate_keys(const FrameSink& sink);

 // Tear down; zeroizes key material.
 void close();

 // Accessors.
 enum class State {
     IDLE,
     WAIT_SERVER_HELLO,
     WAIT_FINISHED,
     ESTABLISHED,
     CLOSED
 };
 State state() const noexcept;
 std::uint16_t session_id() const noexcept;
 std::uint16_t tx_key_id() const noexcept;
 std::uint32_t tx_sequence() const noexcept;
 std::uint32_t rx_sequence() const noexcept;

 // Test/diagnostic hooks.
 void set_rx_sequence_for_test(std::uint32_t v);

private:
    SessionImpl* impl_;
};

// ---------------------------------------------------------------------------
// StreamDecoder: incremental parser for byte-oriented serial/tunnel links.
// Resynchronizes on garbage, enforces length caps, hands complete frames to
// the callback.
// ---------------------------------------------------------------------------
class StreamDecoder {
public:
 explicit StreamDecoder(std::uint16_t max_payload_length = MAX_16);

 // Push any number of link bytes. Complete frames are reported via cb.
 Status feed(const std::uint8_t* data, std::size_t n,
             const std::function<void(const std::uint8_t*, std::size_t)>& cb);
 void reset();

private:
 std::vector<std::uint8_t> buf_;
 std::uint16_t max_payload_;
};

} // namespace sscp
