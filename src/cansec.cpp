#include "cansec/cansec.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace cansec {

namespace {

void writeBe16(Byte* dst, std::uint16_t value) noexcept {
    dst[0] = static_cast<Byte>((value >> 8) & 0xFFu);
    dst[1] = static_cast<Byte>(value & 0xFFu);
}

void writeBe32(Byte* dst, std::uint32_t value) noexcept {
    dst[0] = static_cast<Byte>((value >> 24) & 0xFFu);
    dst[1] = static_cast<Byte>((value >> 16) & 0xFFu);
    dst[2] = static_cast<Byte>((value >> 8) & 0xFFu);
    dst[3] = static_cast<Byte>(value & 0xFFu);
}

std::uint32_t readBe32(const Byte* src) noexcept {
    return (static_cast<std::uint32_t>(src[0]) << 24) |
           (static_cast<std::uint32_t>(src[1]) << 16) |
           (static_cast<std::uint32_t>(src[2]) << 8) |
           static_cast<std::uint32_t>(src[3]);
}

void appendBe16(ByteVec& out, std::uint16_t value) {
    const std::size_t offset = out.size();
    out.resize(offset + 2);
    writeBe16(out.data() + offset, value);
}

void appendBe32(ByteVec& out, std::uint32_t value) {
    const std::size_t offset = out.size();
    out.resize(offset + 4);
    writeBe32(out.data() + offset, value);
}

bool isValidSaConfig(const SaConfig& config) {
    if (config.windowWidth == 0 || config.windowWidth > MAX_REPLAY_WINDOW) {
        return false;
    }
    if (config.key.empty()) {
        return false;
    }
    switch (config.suite) {
        case CipherSuite::Aes128Gcm:
            return config.key.size() == 16;
        case CipherSuite::Aes192Gcm:
            return config.key.size() == 24;
        case CipherSuite::Aes256Gcm:
            return config.key.size() == 32;
        case CipherSuite::CustomAead:
            return true;
    }
    return false;
}

}  // namespace

const char* toString(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::Bypassed: return "Bypassed";
        case ErrorCode::BadFrameMeta: return "BadFrameMeta";
        case ErrorCode::PlaintextDowngrade: return "PlaintextDowngrade";
        case ErrorCode::ModeDowngrade: return "ModeDowngrade";
        case ErrorCode::BadHeader: return "BadHeader";
        case ErrorCode::TruncatedFrame: return "TruncatedFrame";
        case ErrorCode::DlcLengthMismatch: return "DlcLengthMismatch";
        case ErrorCode::UnknownSci: return "UnknownSci";
        case ErrorCode::SciPolicyMismatch: return "SciPolicyMismatch";
        case ErrorCode::StaleAssociation: return "StaleAssociation";
        case ErrorCode::PnZero: return "PnZero";
        case ErrorCode::PnDuplicate: return "PnDuplicate";
        case ErrorCode::PnOutOfWindow: return "PnOutOfWindow";
        case ErrorCode::SaExhaustedLocked: return "SaExhaustedLocked";
        case ErrorCode::AuthFailed: return "AuthFailed";
        case ErrorCode::AeadError: return "AeadError";
        case ErrorCode::SealerError: return "SealerError";
    }
    return "Unknown";
}

bool encodeHeader(const CanSecHeader& header, Byte out[CANSEC_HEADER_SIZE]) noexcept {
    if (out == nullptr) {
        return false;
    }
    if (header.version > 0x0Fu) {
        return false;
    }
    const auto suiteNibble = static_cast<std::uint8_t>(header.suite);
    if (suiteNibble > 0x0Fu) {
        return false;
    }
    if (header.mode != CipherMode::AuthOnly && header.mode != CipherMode::AuthEnc) {
        return false;
    }

    std::fill(out, out + CANSEC_HEADER_SIZE, static_cast<Byte>(0));
    out[0] = static_cast<Byte>((static_cast<unsigned>(header.version) << 4) |
                               (suiteNibble & 0x0Fu));
    out[1] = static_cast<Byte>((header.sc ? 0x80u : 0x00u) |
                               ((static_cast<unsigned>(header.mode) & 0x07u) << 4));
    // Bytes 2..3 and 16..19 are reserved zero and covered by the AAD.
    writeBe32(out + 4, header.sci);
    writeBe32(out + 8, header.pn);
    writeBe32(out + 12, header.an);
    return true;
}

bool parseHeader(const Byte* wire, std::size_t length, CanSecHeader& out) noexcept {
    if (wire == nullptr || length < CANSEC_HEADER_SIZE) {
        return false;
    }
    if ((wire[0] >> 4) != CANSEC_VERSION) {
        return false;
    }

    CipherSuite suite;
    switch (wire[0] & 0x0Fu) {
        case 1: suite = CipherSuite::Aes128Gcm; break;
        case 2: suite = CipherSuite::Aes256Gcm; break;
        case 3: suite = CipherSuite::Aes192Gcm; break;
        case 0x0Fu: suite = CipherSuite::CustomAead; break;
        default: return false;
    }

    CipherMode mode;
    const std::uint8_t modeNibble = static_cast<std::uint8_t>((wire[1] >> 4) & 0x07u);
    if (modeNibble == static_cast<std::uint8_t>(CipherMode::AuthOnly)) {
        mode = CipherMode::AuthOnly;
    } else if (modeNibble == static_cast<std::uint8_t>(CipherMode::AuthEnc)) {
        mode = CipherMode::AuthEnc;
    } else {
        return false;
    }

    out = CanSecHeader{};
    out.version = static_cast<std::uint8_t>(wire[0] >> 4);
    out.suite = suite;
    out.mode = mode;
    out.sc = (wire[1] & 0x80u) != 0;
    out.sci = readBe32(wire + 4);
    out.pn = readBe32(wire + 8);
    out.an = readBe32(wire + 12);
    return true;
}

ByteVec buildBindingAad(const FrameMeta& meta,
                        const Byte* headerWire,
                        std::size_t headerLength) {
    ByteVec aad;
    aad.reserve(4 + 2 + 1 + 1 + 4 + 2 + headerLength);
    static const Byte kMagic[4] = {'C', 'S', 'E', 'C'};
    aad.insert(aad.end(), kMagic, kMagic + 4);
    appendBe16(aad, static_cast<std::uint16_t>(meta.priorityId & MAX_PRIORITY_ID));
    aad.push_back(meta.sdt);
    aad.push_back(meta.vcid);
    appendBe32(aad, meta.af);
    appendBe16(aad, static_cast<std::uint16_t>(meta.dlc & MAX_DLC_FIELD));
    if (headerWire != nullptr && headerLength != 0) {
        aad.insert(aad.end(), headerWire, headerWire + headerLength);
    }
    return aad;
}

GcmNonce makeNonce(const NonceSalt& salt, std::uint32_t pn) noexcept {
    GcmNonce nonce{};
    for (std::size_t i = 0; i < salt.size(); ++i) {
        nonce[i] = salt[i];
    }
    writeBe32(nonce.data() + 8, pn);
    return nonce;
}

// ---------------------------------------------------------------------------
// ReplayWindow
// ---------------------------------------------------------------------------

ReplayWindow::ReplayWindow(std::size_t width)
    : width_(width == 0 ? DEFAULT_REPLAY_WINDOW : std::min(width, MAX_REPLAY_WINDOW)),
      bits_((width_ + 63u) / 64u, 0) {}

std::size_t ReplayWindow::width() const noexcept { return width_; }

std::uint32_t ReplayWindow::highest() const noexcept { return highest_; }

std::int64_t ReplayWindow::lowerBound() const noexcept {
    return static_cast<std::int64_t>(highest_) - static_cast<std::int64_t>(width_) + 1;
}

bool ReplayWindow::bitAt(std::size_t index) const noexcept {
    return (bits_[index / 64u] & (std::uint64_t{1} << (index % 64u))) != 0;
}

void ReplayWindow::setBit(std::size_t index) {
    bits_[index / 64u] |= (std::uint64_t{1} << (index % 64u));
}

ReplayWindow::Verdict ReplayWindow::check(std::uint32_t pn) const noexcept {
    if (pn == 0) {
        return Verdict::Zero;
    }
    if (highest_ == 0) {
        return Verdict::Accept;
    }
    const std::int64_t lower = lowerBound();
    if (static_cast<std::int64_t>(pn) < lower) {
        return Verdict::Old;
    }
    if (pn > highest_) {
        return Verdict::Accept;
    }
    const std::size_t index = static_cast<std::size_t>(static_cast<std::int64_t>(pn) - lower);
    return bitAt(index) ? Verdict::Duplicate : Verdict::Accept;
}

void ReplayWindow::commit(std::uint32_t pn) {
    if (highest_ == 0) {
        highest_ = pn;
        std::fill(bits_.begin(), bits_.end(), std::uint64_t{0});
        setBit(width_ - 1);  // PN == highest maps to the top bit
        return;
    }

    if (pn > highest_) {
        const std::size_t shift = static_cast<std::size_t>(pn - highest_);
        const std::size_t wordShift = shift / 64u;
        const unsigned bitShift = static_cast<unsigned>(shift % 64u);

        std::vector<std::uint64_t> moved(bits_.size(), 0);
        for (std::size_t i = 0; i < bits_.size(); ++i) {
            const std::size_t sourceWord = i + wordShift;
            if (sourceWord >= bits_.size()) {
                continue;
            }
            std::uint64_t value = bits_[sourceWord] >> bitShift;
            if (bitShift != 0 && sourceWord + 1 < bits_.size()) {
                value |= bits_[sourceWord + 1] << (64u - bitShift);
            }
            moved[i] = value;
        }
        bits_.swap(moved);
        highest_ = pn;
        setBit(width_ - 1);
        return;
    }

    const std::size_t index =
        static_cast<std::size_t>(static_cast<std::int64_t>(pn) - lowerBound());
    setBit(index);
}

bool ReplayWindow::contains(std::uint32_t pn) const noexcept {
    if (highest_ == 0 || pn == 0) {
        return false;
    }
    const std::int64_t lower = lowerBound();
    const std::int64_t value = static_cast<std::int64_t>(pn);
    if (value < lower || pn > highest_) {
        return false;
    }
    return bitAt(static_cast<std::size_t>(value - lower));
}

void ReplayWindow::reset(std::size_t width) {
    width_ = (width == 0 ? DEFAULT_REPLAY_WINDOW : std::min(width, MAX_REPLAY_WINDOW));
    bits_.assign((width_ + 63u) / 64u, 0);
    highest_ = 0;
}

// ---------------------------------------------------------------------------
// PolicyTable
// ---------------------------------------------------------------------------

bool PolicyRule::matches(const FrameMeta& meta) const noexcept {
    return enabled && meta.vcid == vcid && meta.priorityId == priorityId && meta.af == af;
}

void PolicyTable::upsert(const PolicyRule& rule) {
    rules_[Key{rule.vcid, rule.priorityId, rule.af}] = rule;
}

bool PolicyTable::erase(std::uint8_t vcid, std::uint16_t priorityId, std::uint32_t af) {
    return rules_.erase(Key{vcid, priorityId, af}) > 0;
}

const PolicyRule* PolicyTable::find(const FrameMeta& meta) const {
    const auto it = rules_.find(Key{meta.vcid, meta.priorityId, meta.af});
    return it == rules_.end() ? nullptr : &it->second;
}

std::size_t PolicyTable::size() const noexcept { return rules_.size(); }

void PolicyTable::clear() noexcept { rules_.clear(); }

// ---------------------------------------------------------------------------
// SecureAssociation
// ---------------------------------------------------------------------------

SecureAssociation::SecureAssociation(const SaConfig& config)
    : config_(config), window_(config.windowWidth) {}

const SaConfig& SecureAssociation::config() const noexcept { return config_; }

ReplayWindow& SecureAssociation::window() noexcept { return window_; }

const ReplayWindow& SecureAssociation::window() const noexcept { return window_; }

bool SecureAssociation::exhaustedLocked() const noexcept { return exhaustedLocked_; }

void SecureAssociation::setExhaustedLocked(bool locked) noexcept { exhaustedLocked_ = locked; }

void SecureAssociation::rotate(const SaConfig& config) {
    config_ = config;
    window_.reset(config.windowWidth);
    exhaustedLocked_ = false;
}

// ---------------------------------------------------------------------------
// CanSecProcessor
// ---------------------------------------------------------------------------

CanSecProcessor::CanSecProcessor(PolicyTable& policy, Aead& aead, AlarmSink sink)
    : policy_(policy), aead_(aead), sink_(std::move(sink)) {}

void CanSecProcessor::setCanSecSdt(std::uint8_t sdt) noexcept { cansecSdt_ = sdt; }

std::uint8_t CanSecProcessor::canSecSdt() const noexcept { return cansecSdt_; }

void CanSecProcessor::raiseAlarm_(const Alarm& alarm) {
    alarms_.push_back(alarm);
    if (sink_) {
        sink_(alarm);
    }
}

bool CanSecProcessor::installSa(const SaConfig& config) {
    if (!isValidSaConfig(config)) {
        return false;
    }
    associations_[config.sci] = std::make_unique<SecureAssociation>(config);
    return true;
}

bool CanSecProcessor::rotateSa(std::uint32_t sci, const SaConfig& newConfig) {
    SaConfig config = newConfig;
    config.sci = sci;
    if (!isValidSaConfig(config)) {
        return false;
    }
    const auto it = associations_.find(sci);
    if (it == associations_.end()) {
        return installSa(config);
    }
    it->second->rotate(config);
    return true;
}

bool CanSecProcessor::removeSa(std::uint32_t sci) {
    return associations_.erase(sci) > 0;
}

bool CanSecProcessor::hasSa(std::uint32_t sci) const {
    return associations_.find(sci) != associations_.end();
}

const SecureAssociation* CanSecProcessor::sa(std::uint32_t sci) const {
    const auto it = associations_.find(sci);
    return it == associations_.end() ? nullptr : it->second.get();
}

bool CanSecProcessor::saLocked(std::uint32_t sci) const {
    const SecureAssociation* association = sa(sci);
    return association != nullptr && association->exhaustedLocked();
}

const std::vector<Alarm>& CanSecProcessor::alarms() const noexcept { return alarms_; }

void CanSecProcessor::clearAlarms() { alarms_.clear(); }

VerifyResult CanSecProcessor::verify(const FrameMeta& meta,
                                      const Byte* payload,
                                      std::size_t length) {
    VerifyResult result;

    auto reject = [&](ErrorCode code,
                      std::uint32_t sci,
                      std::uint32_t pn,
                      std::string detail) -> VerifyResult {
        result.code = code;
        result.accepted = false;
        Alarm alarm{code, meta.vcid, meta.priorityId, meta.af, sci, pn, std::move(detail)};
        raiseAlarm_(alarm);
        return result;
    };

    if (meta.priorityId > MAX_PRIORITY_ID || meta.dlc > MAX_DLC_FIELD) {
        return reject(ErrorCode::BadFrameMeta, 0, 0,
                       "PriorityID or DLC outside the 11-bit field range");
    }

    const PolicyRule* rule = policy_.find(meta);
    if (rule == nullptr || !rule->enabled) {
        result.code = ErrorCode::Bypassed;
        result.bypassed = true;
        return result;
    }
    result.rule = rule;

    // Invariant 1a: anti-stripping. A non-CANsec SDT on a policy-protected tuple is a
    // plaintext/downgraded frame and is rejected before any payload parsing.
    if (meta.sdt != cansecSdt_) {
        return reject(ErrorCode::PlaintextDowngrade, 0, 0,
                      "SDT is not the CANsec marker; security header stripped or plaintext frame");
    }

    // Invariant 4: every later access is bounded by this check.
    if (length < CANSEC_HEADER_SIZE + CANSEC_TAG_SIZE) {
        return reject(ErrorCode::TruncatedFrame, 0, 0,
                       "payload length is below CANsec header + AuthTag size");
    }
    if (static_cast<std::size_t>(meta.dlc) + 1u != length) {
        return reject(ErrorCode::DlcLengthMismatch, 0, 0,
                       "frame buffer length does not equal DLC + 1");
    }

    CanSecHeader header;
    if (!parseHeader(payload, length, header)) {
        return reject(ErrorCode::BadHeader, 0, 0,
                       "unsupported version/cipher suite/mode or malformed CANsec header");
    }
    result.header = header;

    if (!header.sc) {
        return reject(ErrorCode::BadHeader, header.sci, header.pn,
                       "SC secure-channel-present flag is not set");
    }

    // Invariant 1b: channel minimum security level (e.g. require AUTH-ENC, reject AUTH-ONLY).
    if (static_cast<std::uint8_t>(header.mode) < static_cast<std::uint8_t>(rule->minMode)) {
        return reject(ErrorCode::ModeDowngrade, header.sci, header.pn,
                       "CipherMode is below the policy minimum security level");
    }

    const auto saIt = associations_.find(header.sci);
    if (saIt == associations_.end()) {
        return reject(ErrorCode::UnknownSci, header.sci, header.pn,
                       "no security association installed for the carried SCI");
    }
    SecureAssociation& association = *saIt->second;

    // Explicit channel binding at policy level (SCI confusion defense in depth).
    if (rule->pinSci && rule->requiredSci != header.sci) {
        return reject(ErrorCode::SciPolicyMismatch, header.sci, header.pn,
                       "carried SCI does not match the policy-pinned secure channel");
    }

    // Association binding: frames from a superseded AN are rejected after explicit rotation.
    if (header.an != association.config().an) {
        return reject(ErrorCode::StaleAssociation, header.sci, header.pn,
                       "header Association Number is not the current SA generation");
    }

    // Invariant 3: exhaustion lock takes precedence over window logic; no silent wrap.
    if (association.exhaustedLocked()) {
        return reject(ErrorCode::SaExhaustedLocked, header.sci, header.pn,
                       "SA locked after PN reached 0xFFFFFFFF; explicit AN rotation required");
    }

    const ReplayWindow::Verdict pnVerdict = association.window().check(header.pn);
    if (pnVerdict == ReplayWindow::Verdict::Zero) {
        return reject(ErrorCode::PnZero, header.sci, header.pn, "Packet Number 0 is forbidden");
    }
    if (pnVerdict == ReplayWindow::Verdict::Duplicate) {
        return reject(ErrorCode::PnDuplicate, header.sci, header.pn,
                       "Packet Number already present in the replay window");
    }
    if (pnVerdict == ReplayWindow::Verdict::Old) {
        return reject(ErrorCode::PnOutOfWindow, header.sci, header.pn,
                       "Packet Number is below the sliding window lower bound");
    }

    const std::size_t middleLength = length - CANSEC_HEADER_SIZE - CANSEC_TAG_SIZE;
    const Byte* middle = payload + CANSEC_HEADER_SIZE;
    const Byte* tagPointer = payload + CANSEC_HEADER_SIZE + middleLength;

    AuthTag tag{};
    std::copy(tagPointer, tagPointer + CANSEC_TAG_SIZE, tag.begin());

    // Invariant 2: AAD binds PriorityID, SDT, VCID, AF, DLC and the whole header.
    ByteVec bindingAad = buildBindingAad(meta, payload, CANSEC_HEADER_SIZE);
    const GcmNonce nonce = makeNonce(association.config().salt, header.pn);

    ByteVec recovered;
    bool authenticated = false;

    if (header.mode == CipherMode::AuthEnc) {
        ByteVec ciphertext(middle, middle + middleLength);
        authenticated = aead_.open(association.config().key, nonce, bindingAad,
                                    ciphertext, tag, recovered);
        if (!authenticated) {
            return reject(ErrorCode::AuthFailed, header.sci, header.pn,
                           "AEAD tag mismatch: grafting, tampering or wrong key");
        }
    } else {
        // AUTH-ONLY: the SDU is plaintext on the wire but must be covered by the tag, so it
        // is fed as additional AAD to the AEAD (AES-GCM with empty plaintext == GMAC).
        ByteVec authAad = std::move(bindingAad);
        authAad.insert(authAad.end(), middle, middle + middleLength);
        ByteVec emptyCiphertext;
        authenticated = aead_.open(association.config().key, nonce, authAad,
                                    emptyCiphertext, tag, recovered);
        if (!authenticated) {
            return reject(ErrorCode::AuthFailed, header.sci, header.pn,
                           "AEAD tag mismatch: grafting, tampering or wrong key");
        }
        recovered.assign(middle, middle + middleLength);
    }

    // Commit freshness state only after the cryptographic proof succeeds.
    association.window().commit(header.pn);
    if (header.pn == PN_EXHAUSTION_LIMIT) {
        association.setExhaustedLocked(true);
    }

    result.code = ErrorCode::Ok;
    result.accepted = true;
    result.plaintext = std::move(recovered);
    return result;
}

VerifyResult CanSecProcessor::verify(const FrameMeta& meta, const ByteVec& payload) {
    return verify(meta, payload.empty() ? nullptr : payload.data(), payload.size());
}

// ---------------------------------------------------------------------------
// CanSecSealer
// ---------------------------------------------------------------------------

CanSecSealer::CanSecSealer(Aead& aead, SaConfig config, std::uint8_t sdt)
    : aead_(aead), config_(std::move(config)), sdt_(sdt) {}

void CanSecSealer::rotate(const SaConfig& config) {
    config_ = config;
    nextPn_ = 1;
    txExhausted_ = false;
}

const SaConfig& CanSecSealer::config() const noexcept { return config_; }

std::uint32_t CanSecSealer::nextPn() const noexcept { return nextPn_; }

CanSecSealer::SealedFrame CanSecSealer::seal(const FrameMeta& meta,
                                              const ByteVec& applicationPayload,
                                              CipherMode mode) {
    if (txExhausted_) {
        return SealedFrame{meta, ByteVec{}, 0, false, ErrorCode::SealerError};
    }
    const std::uint32_t pn = nextPn_;
    if (pn == PN_EXHAUSTION_LIMIT) {
        txExhausted_ = true;  // do not wrap the counter to 0
    } else {
        nextPn_ = pn + 1;
    }
    return build(meta, applicationPayload, mode, pn);
}

CanSecSealer::SealedFrame CanSecSealer::sealAtPn(const FrameMeta& meta,
                                                  const ByteVec& applicationPayload,
                                                  CipherMode mode,
                                                  std::uint32_t pn) {
    return build(meta, applicationPayload, mode, pn);
}

CanSecSealer::SealedFrame CanSecSealer::build(const FrameMeta& meta,
                                                const ByteVec& applicationPayload,
                                                CipherMode mode,
                                                std::uint32_t pn) {
    SealedFrame frame;
    frame.meta = meta;
    frame.pn = pn;
    frame.meta.sdt = sdt_;

    if (applicationPayload.size() > MAX_SDU_SIZE) {
        frame.code = ErrorCode::SealerError;
        return frame;
    }

    // The CAN XL DLC field is the raw length minus one and covers the whole CANsec payload
    // (header + middle + tag). Resolve it before building the AAD so sender and receiver
    // bind the exact same DLC value.
    const std::size_t totalLength =
        CANSEC_HEADER_SIZE + applicationPayload.size() + CANSEC_TAG_SIZE;
    if (totalLength > MAX_CANXL_PAYLOAD) {
        frame.code = ErrorCode::SealerError;
        return frame;
    }
    frame.meta.dlc = static_cast<std::uint16_t>(totalLength - 1u);

    CanSecHeader header;
    header.version = CANSEC_VERSION;
    header.suite = config_.suite;
    header.mode = mode;
    header.sc = true;
    header.sci = config_.sci;
    header.pn = pn;
    header.an = config_.an;

    Byte headerWire[CANSEC_HEADER_SIZE] = {};
    if (!encodeHeader(header, headerWire)) {
        frame.code = ErrorCode::BadHeader;
        return frame;
    }

    const ByteVec bindingAad = buildBindingAad(frame.meta, headerWire, CANSEC_HEADER_SIZE);
    const GcmNonce nonce = makeNonce(config_.salt, pn);
    AuthTag tag{};
    ByteVec middle;

    if (mode == CipherMode::AuthEnc) {
        ByteVec ciphertext;
        if (!aead_.seal(config_.key, nonce, bindingAad, applicationPayload, ciphertext, tag)) {
            frame.code = ErrorCode::AeadError;
            return frame;
        }
        middle = std::move(ciphertext);
    } else {
        ByteVec authAad = bindingAad;
        authAad.insert(authAad.end(), applicationPayload.begin(), applicationPayload.end());
        ByteVec emptyPlaintext;
        ByteVec emptyCiphertext;
        if (!aead_.seal(config_.key, nonce, authAad, emptyPlaintext, emptyCiphertext, tag)) {
            frame.code = ErrorCode::AeadError;
            return frame;
        }
        middle = applicationPayload;
    }

    frame.payload.reserve(CANSEC_HEADER_SIZE + middle.size() + CANSEC_TAG_SIZE);
    frame.payload.insert(frame.payload.end(), headerWire, headerWire + CANSEC_HEADER_SIZE);
    frame.payload.insert(frame.payload.end(), middle.begin(), middle.end());
    frame.payload.insert(frame.payload.end(), tag.begin(), tag.end());

    frame.ok = true;
    frame.code = ErrorCode::Ok;
    return frame;
}

}  // namespace cansec
