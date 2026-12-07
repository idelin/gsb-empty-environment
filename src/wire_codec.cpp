#include "rfid/protocol.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <random>

namespace rfid::auth {

Status makeStatus(Error code, std::string message) {
    return Status{code, std::move(message)};
}

const char* errorName(Error code) {
    switch (code) {
        case Error::Ok: return "Ok";
        case Error::InvalidArgument: return "InvalidArgument";
        case Error::TruncatedFrame: return "TruncatedFrame";
        case Error::InvalidCsi: return "InvalidCsi";
        case Error::UnsupportedProfile: return "UnsupportedProfile";
        case Error::InvalidStep: return "InvalidStep";
        case Error::UnknownKeyId: return "UnknownKeyId";
        case Error::KeyLocked: return "KeyLocked";
        case Error::ReplayDetected: return "ReplayDetected";
        case Error::ChallengeMismatch: return "ChallengeMismatch";
        case Error::StateConflict: return "StateConflict";
        case Error::TokenInvalid: return "TokenInvalid";
        case Error::CrossProfileReflection: return "CrossProfileReflection";
        case Error::ProfileDowngrade: return "ProfileDowngrade";
        case Error::ProtectionDowngrade: return "ProtectionDowngrade";
        case Error::MemoryDescriptorMismatch: return "MemoryDescriptorMismatch";
        case Error::MemoryOutOfRange: return "MemoryOutOfRange";
        case Error::MemoryVerificationFailed: return "MemoryVerificationFailed";
        case Error::RelayDelay: return "RelayDelay";
        case Error::FrameTooLarge: return "FrameTooLarge";
    }
    return "Unknown";
}

namespace {

Bytes encodeWire(const AuthMessage& message) {
    wire::BitWriter writer;
    writer.writeByte(message.csi);
    writer.writeBits(static_cast<std::uint64_t>(message.step), 1);
    writer.writeBits(static_cast<std::uint64_t>(message.profile), 2);
    writer.writeByte(message.keyId);

    for (std::uint8_t byte : message.iChallenge) {
        writer.writeByte(byte);
    }
    for (std::uint8_t byte : message.tChallenge) {
        writer.writeByte(byte);
    }

    writer.writeBits(static_cast<std::uint64_t>(message.protection), 2);
    writer.writeBits(message.memory.area & 0x03U, 2);
    writer.writeBits(message.memory.offsetBlocks, 16);
    writer.writeBits(message.memory.blockCount, 8);
    writer.alignToByte();

    writer.writeBytes(message.authenticator);
    writer.writeBytes(message.protectedData.data(),
                      message.protectedData.size());
    return writer.take();
}

bool readEightBitArray(wire::BitReader& reader, Challenge80& output) {
    for (std::uint8_t& byte : output) {
        std::uint64_t value = 0;
        if (!reader.readBits(8, value)) {
            return false;
        }
        byte = static_cast<std::uint8_t>(value);
    }
    return true;
}

Status decodeWire(const Bytes& wire, AuthMessage& output) {
    if (wire.size() < kHeaderBytes + kBlockBytes) {
        return makeStatus(Error::TruncatedFrame,
                          "frame is shorter than fixed header plus authenticator");
    }
    if ((wire.size() - kHeaderBytes - kBlockBytes) % kBlockBytes != 0) {
        return makeStatus(Error::TruncatedFrame,
                          "protected payload is not a whole number of 128-bit blocks");
    }

    wire::BitReader reader(wire);
    std::uint8_t csi = 0;
    std::uint64_t stepValue = 0;
    std::uint64_t profileValue = 0;
    std::uint8_t keyId = 0;
    std::uint64_t protectionValue = 0;
    std::uint64_t areaValue = 0;
    std::uint64_t offsetValue = 0;
    std::uint64_t countValue = 0;
    Challenge80 iChallenge{};
    Challenge80 tChallenge{};
    Block128 authenticator{};

    if (!reader.readByte(csi) || !reader.readBits(1, stepValue) ||
        !reader.readBits(2, profileValue) || !reader.readByte(keyId) ||
        !readEightBitArray(reader, iChallenge) ||
        !readEightBitArray(reader, tChallenge) ||
        !reader.readBits(2, protectionValue) ||
        !reader.readBits(2, areaValue) ||
        !reader.readBits(16, offsetValue) ||
        !reader.readBits(8, countValue)) {
        return makeStatus(Error::TruncatedFrame, "failed to read packed header");
    }

    if (csi != kCsiAes128) {
        return makeStatus(Error::InvalidCsi,
                          "only Crypto Suite 0 (CSI=0x00, AES-128) is supported");
    }

    reader.alignToByte();
    if (!reader.readBytes(authenticator)) {
        return makeStatus(Error::TruncatedFrame, "failed to read authenticator");
    }

    output = AuthMessage{};
    output.csi = csi;
    output.step = (stepValue == 0) ? Step::First : Step::Second;
    output.profile = static_cast<Profile>(profileValue);
    output.keyId = keyId;
    output.iChallenge = iChallenge;
    output.tChallenge = tChallenge;
    output.authenticator = authenticator;
    output.protection = static_cast<ProtectionMode>(protectionValue);
    output.memory.area = static_cast<std::uint8_t>(areaValue);
    output.memory.offsetBlocks = static_cast<std::uint16_t>(offsetValue);
    output.memory.blockCount = static_cast<std::uint8_t>(countValue);
    return Status{};
}

}  // namespace

Bytes encodeAuthenticateCommand(const AuthMessage& message) {
    return encodeWire(message);
}

Status decodeAuthenticateCommand(const Bytes& wire, AuthMessage& output) {
    AuthMessage decoded;
    Status status = decodeWire(wire, decoded);
    if (!status.ok()) {
        return status;
    }
    output = std::move(decoded);
    const std::size_t payloadOffset = kHeaderBytes + kBlockBytes;
    output.protectedData.assign(wire.begin() + static_cast<std::ptrdiff_t>(payloadOffset),
                                wire.end());
    return Status{};
}

Bytes encodeCryptoResponse(const AuthMessage& message) {
    return encodeWire(message);
}

Status decodeCryptoResponse(const Bytes& wire, AuthMessage& output) {
    return decodeAuthenticateCommand(wire, output);
}

std::uint64_t RandomSource::nextU64() {
    std::array<std::uint8_t, 8> bytes{};
    fillBytes(bytes.data(), bytes.size());
    std::uint64_t value = 0;
    for (std::uint8_t byte : bytes) {
        value = (value << 8) | byte;
    }
    return value;
}

Challenge80 RandomSource::nextChallenge80() {
    Challenge80 challenge{};
    fillBytes(challenge.data(), challenge.size());
    return challenge;
}

std::uint16_t RandomSource::nextTrnd16() {
    std::array<std::uint8_t, 2> bytes{};
    fillBytes(bytes.data(), bytes.size());
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[0]) << 8) |
                                      bytes[1]);
}

SystemRandom::SystemRandom() : state_(std::random_device{}()) {
    std::mt19937_64 generator(state_);
    state_ = generator();
}

void SystemRandom::fillBytes(std::uint8_t* output, std::size_t length) {
    std::mt19937_64 generator(state_ ^ static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(output)));
    for (std::size_t offset = 0; offset < length; ) {
        const std::uint64_t word = generator();
        for (int byte = 0; byte < 8 && offset < length; ++byte, ++offset) {
            output[offset] = static_cast<std::uint8_t>(word >> (byte * 8));
        }
    }
    state_ = generator();
}

SequenceRandom::SequenceRandom(std::uint64_t seed) : state_(seed) {}

void SequenceRandom::reset(std::uint64_t seed) {
    state_ = seed;
}

void SequenceRandom::fillBytes(std::uint8_t* output, std::size_t length) {
    for (std::size_t index = 0; index < length; ++index) {
        state_ = state_ * 6364136223846793005ULL + 1442695040888963407ULL;
        output[index] = static_cast<std::uint8_t>((state_ >> 32) ^ index);
    }
}

std::uint64_t SystemClock::nowMs() const {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

ManualClock::ManualClock(std::uint64_t nowMs) : nowMs_(nowMs) {}

std::uint64_t ManualClock::nowMs() const { return nowMs_; }

void ManualClock::advance(std::uint64_t deltaMs) { nowMs_ += deltaMs; }

void ManualClock::set(std::uint64_t nowMs) { nowMs_ = nowMs; }

bool ReplayGuard::noteIssued(const Challenge80& challenge) {
    if (issued_.count(challenge) != 0 || consumed_.count(challenge) != 0) {
        return false;
    }
    issued_.insert(challenge);
    return true;
}

void ReplayGuard::markConsumed(const Challenge80& challenge) {
    consumed_.insert(challenge);
}

bool ReplayGuard::isConsumed(const Challenge80& challenge) const {
    return consumed_.count(challenge) != 0;
}

bool ReplayGuard::wasIssued(const Challenge80& challenge) const {
    return issued_.count(challenge) != 0;
}

void ReplayGuard::clear() {
    issued_.clear();
    consumed_.clear();
}

std::size_t ReplayGuard::issuedCount() const { return issued_.size(); }

FailureTracker::FailureTracker(std::uint32_t maxConsecutiveFailures,
                               std::uint64_t keyLockoutMs)
    : maxFailures_(maxConsecutiveFailures), lockoutMs_(keyLockoutMs) {}

bool FailureTracker::isLocked(std::uint8_t keyId, std::uint64_t nowMs) const {
    const auto found = states_.find(keyId);
    if (found == states_.end() || found->second.consecutiveFailures < maxFailures_) {
        return false;
    }
    if (lockoutMs_ == 0) {
        return true;
    }
    return nowMs < found->second.lockedUntilMs;
}

void FailureTracker::recordFailure(std::uint8_t keyId, std::uint64_t nowMs) {
    FailureState& state = states_[keyId];
    ++state.consecutiveFailures;
    if (state.consecutiveFailures >= maxFailures_) {
        state.locked = true;
        state.lockedUntilMs = (lockoutMs_ == 0)
                                  ? std::numeric_limits<std::uint64_t>::max()
                                  : nowMs + lockoutMs_;
    }
}

void FailureTracker::recordSuccess(std::uint8_t keyId) {
    states_[keyId] = FailureState{};
}

void FailureTracker::resetKey(std::uint8_t keyId) {
    states_[keyId] = FailureState{};
}

std::uint32_t FailureTracker::failureCount(std::uint8_t keyId) const {
    const auto found = states_.find(keyId);
    return found == states_.end() ? 0 : found->second.consecutiveFailures;
}

const FailureState& FailureTracker::state(std::uint8_t keyId) const {
    static const FailureState empty{};
    const auto found = states_.find(keyId);
    return found == states_.end() ? empty : found->second;
}

void KeyStore::putKey(std::uint8_t keyId, const Key128& key) {
    profiles_[keyId].key = key;
}

bool KeyStore::findKey(std::uint8_t keyId, Key128& keyOut) const {
    const auto found = profiles_.find(keyId);
    if (found == profiles_.end()) {
        return false;
    }
    keyOut = found->second.key;
    return true;
}

void KeyStore::setProtectedBlock(std::uint8_t keyId, std::uint16_t blockOffset,
                                 const Block128& block) {
    profiles_[keyId].protectedBlocks[blockOffset] = block;
}

const std::map<std::uint16_t, Block128>* KeyStore::protectedBlocks(
    std::uint8_t keyId) const {
    const auto found = profiles_.find(keyId);
    if (found == profiles_.end()) {
        return nullptr;
    }
    return &found->second.protectedBlocks;
}

bool KeyStore::containsKey(std::uint8_t keyId) const {
    return profiles_.count(keyId) != 0;
}

}  // namespace rfid::auth
