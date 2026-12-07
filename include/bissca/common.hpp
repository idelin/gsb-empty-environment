#pragma once

// Shared foundations for the zero-dependency BISS-CA (EBU Tech 3292 style)
// receiver library: byte buffers, big-endian codecs, error type and a small
// deterministic PRNG used by the CAS-side message builders/tests.

#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <vector>

namespace bissca {

using Bytes = std::vector<uint8_t>;

constexpr size_t TS_PACKET_SIZE = 188;
constexpr uint8_t TS_SYNC_BYTE = 0x47;

// Distinct, machine-checkable failure causes. The host maps these to its own
// logging / alarm handling; unit tests assert on the concrete code.
enum class ErrorCode {
    Ok = 0,
    BadSync,              // TS packet does not start with 0x47
    TruncatedPacket,      // buffer shorter than 188 bytes / field runs past end
    BadAdaptationField,   // AFC=00 reserved or adaptation length overruns packet
    BadMagic,             // BISS-CA message magic mismatch
    BadVersion,           // unsupported protocol version
    BadMessageType,       // unknown EMM/ECM type
    LengthMismatch,       // declared body length / trailing bytes mismatch
    MessageTooShort,
    EmmTargetMismatch,    // EMM receiver digest != local receiver digest
    ReceiverRevoked,      // local receiver index bit set in revocation bitmap
    OaepDecodeFailed,     // RSA-OAEP-SHA256 unwrap / padding check failed
    EswLengthInvalid,     // unwrapped session word is not 16 bytes
    NoSessionKey,         // no valid ESW installed yet (EMM not accepted)
    EcmMalformed,
    EcmMacFailed,         // HMAC-SHA-256 integrity check failed
    EcmCpReplay,          // CP is not strictly greater than the last accepted CP
    EcmPidMismatch,       // ECM bound PID differs from routing context
    EcmDecryptFailed,     // AES-CBC unwrap of CW pair failed
    CleartextDowngrade,   // TSC=00 on a PID mandated to be scrambled
    ReservedTsc,          // TSC=01 (reserved) frame encountered
    NoKeyForPid,          // no installed CW schedule for the packet PID
    CrossPidKey,          // a control word is used outside its bound PID/parity
    PayloadTooShort,      // scrambled payload shorter than one AES block
    CryptoError,          // generic primitive failure (bad key/iv/padding)
    InvalidArgument
};

const char* errorCodeName(ErrorCode code);

class BissCaError : public std::exception {
public:
    BissCaError(ErrorCode code, std::string message)
        : code_(code), message_(std::move(message)) {}

    ErrorCode code() const noexcept { return code_; }
    const char* what() const noexcept override { return message_.c_str(); }

private:
    ErrorCode code_;
    std::string message_;
};

[[noreturn]] void throwError(ErrorCode code, const std::string& message);

// ---- byte / hex helpers ----------------------------------------------------

std::string toHex(const uint8_t* data, size_t len);
std::string toHex(const Bytes& bytes);
Bytes fromHex(const std::string& hex);

uint16_t readU16Be(const uint8_t* p);
uint32_t readU32Be(const uint8_t* p);
uint64_t readU64Be(const uint8_t* p);
void writeU16Be(uint8_t* p, uint16_t v);
void writeU32Be(uint8_t* p, uint32_t v);
void writeU64Be(uint8_t* p, uint64_t v);

// Bounds-checked big-endian cursor used by the message parsers/builders.
class ByteWriter {
public:
    ByteWriter() = default;
    explicit ByteWriter(size_t reserveBytes) { buffer_.reserve(reserveBytes); }

    void u8(uint8_t v) { buffer_.push_back(v); }
    void u16(uint16_t v) {
        uint8_t tmp[2];
        writeU16Be(tmp, v);
        append(tmp, 2);
    }
    void u32(uint32_t v) {
        uint8_t tmp[4];
        writeU32Be(tmp, v);
        append(tmp, 4);
    }
    void bytes(const uint8_t* p, size_t n) { append(p, n); }
    void bytes(const Bytes& b) { append(b.data(), b.size()); }
    void zeros(size_t n) { buffer_.insert(buffer_.end(), n, 0); }

    Bytes take() { return std::move(buffer_); }
    const Bytes& data() const { return buffer_; }
    size_t size() const { return buffer_.size(); }

private:
    void append(const uint8_t* p, size_t n) {
        buffer_.insert(buffer_.end(), p, p + n);
    }
    Bytes buffer_;
};

class ByteReader {
public:
    ByteReader(const uint8_t* p, size_t n) : p_(p), n_(n) {}
    ByteReader(const Bytes& b) : p_(b.data()), n_(b.size()) {}

    size_t remaining() const { return n_ - pos_; }
    size_t position() const { return pos_; }
    bool eof() const { return pos_ >= n_; }

    uint8_t u8();
    uint16_t u16();
    uint32_t u32();
    Bytes takeBytes(size_t n);
    const uint8_t* peek(size_t n); // validates bounds, returns pointer at pos
    void skip(size_t n);

private:
    const uint8_t* p_;
    size_t n_;
    size_t pos_ = 0;
};

// Constant-time equality for secret/MAC/digest comparisons.
bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t n);
bool constantTimeEqual(const Bytes& a, const Bytes& b);

// Deterministic SplitMix64 PRNG. Production deployments may supply their own
// entropy source; the builders accept an abstract Rng so tests are repeatable.
class Rng {
public:
    explicit Rng(uint64_t seed = 0x9e3779b97f4a7c15ULL) : state_(seed) {}

    uint64_t nextU64();
    void fill(uint8_t* out, size_t n);
    Bytes bytes(size_t n);

private:
    uint64_t state_;
};

// MSB-first revocation bitmap helpers (bit index maps to ReceiverIdentity::index).
bool bitmapBitSet(const Bytes& bitmap, uint32_t index);
void bitmapSetBit(Bytes& bitmap, uint32_t index);

} // namespace bissca
