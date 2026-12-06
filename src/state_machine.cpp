#include "ntag424/state_machine.hpp"

#include <stdexcept>
#include <utility>

namespace ntag424 {

const char* authStatusName(AuthStatus status) noexcept {
    switch (status) {
    case AuthStatus::Accepted: return "accepted";
    case AuthStatus::InvalidInput: return "invalid_input";
    case AuthStatus::UnknownTag: return "unknown_tag";
    case AuthStatus::BadPiccData: return "bad_picc_data";
    case AuthStatus::UidMismatch: return "uid_mismatch";
    case AuthStatus::MacMismatch: return "mac_mismatch";
    case AuthStatus::CounterRollback: return "counter_rollback";
    case AuthStatus::DuplicateSubmission: return "duplicate_submission";
    case AuthStatus::CounterExhausted: return "counter_exhausted";
    case AuthStatus::Frozen: return "frozen";
    }
    return "unknown";
}

CounterVerdict evaluateCounter(const TagStateSnapshot& state,
                              std::uint32_t incomingCounter,
                              const AuthPolicy& policy) noexcept {
    if (incomingCounter > policy.counterLimit) {
        return CounterVerdict::Exhausted;
    }
    if (state.hasCounter) {
        if (incomingCounter < state.lastCounter) {
            return CounterVerdict::Rollback;
        }
        if (incomingCounter == state.lastCounter) {
            return CounterVerdict::Duplicate;
        }
    }
    if (policy.maxAcceptedTaps != 0 && state.acceptedTaps >= policy.maxAcceptedTaps) {
        return CounterVerdict::Exhausted;
    }
    return CounterVerdict::Accept;
}

namespace {

Clock defaultClock() {
    return [] { return std::chrono::steady_clock::now(); };
}

VerificationResult makeResult(AuthStatus status, const std::string& message,
                              const SdmTapSubmission& submission,
                              const TagStateSnapshot& state) {
    VerificationResult result;
    result.status = status;
    result.accepted = status == AuthStatus::Accepted;
    result.message = message;
    result.uid = submission.uid;
    result.state = state;
    return result;
}

} // namespace

TagAuthStateMachine::TagAuthStateMachine(TagKeys keys, AuthPolicy policy, Clock clock)
    : keys_(std::move(keys)), policy_(policy), clock_(clock ? std::move(clock) : defaultClock()) {
    if (keys_.metaReadKey.size() != kAes128KeySize ||
        keys_.fileReadKey.size() != kAes128KeySize) {
        throw std::invalid_argument("NTAG tag keys must each be exactly 16 bytes");
    }
    if (policy_.maxConsecutiveFailures == 0) {
        throw std::invalid_argument("maxConsecutiveFailures must be positive");
    }
}

TimePoint TagAuthStateMachine::currentTime() const {
    return clock_();
}

TagStateSnapshot TagAuthStateMachine::snapshotLocked(TimePoint now) const {
    TagStateSnapshot snapshot;
    snapshot.hasCounter = hasCounter_;
    snapshot.lastCounter = lastCounter_;
    snapshot.acceptedTaps = acceptedTaps_;
    snapshot.consecutiveFailures = consecutiveFailures_;

    if (frozenUntil_ != TimePoint{}) {
        snapshot.frozenUntil = frozenUntil_;
        snapshot.frozen = now < frozenUntil_;
    }
    snapshot.exhausted =
        (policy_.maxAcceptedTaps != 0 && acceptedTaps_ >= policy_.maxAcceptedTaps) ||
        (hasCounter_ && lastCounter_ >= policy_.counterLimit);
    return snapshot;
}

TagStateSnapshot TagAuthStateMachine::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return snapshotLocked(currentTime());
}

void TagAuthStateMachine::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    hasCounter_ = false;
    lastCounter_ = 0;
    acceptedTaps_ = 0;
    consecutiveFailures_ = 0;
    frozenUntil_ = TimePoint{};
}

void TagAuthStateMachine::restore(const TagStateSnapshot& snapshot) {
    std::lock_guard<std::mutex> lock(mutex_);
    hasCounter_ = snapshot.hasCounter;
    lastCounter_ = snapshot.lastCounter;
    acceptedTaps_ = snapshot.acceptedTaps;
    consecutiveFailures_ = snapshot.consecutiveFailures;
    frozenUntil_ = snapshot.frozenUntil.value_or(TimePoint{});
}

void TagAuthStateMachine::expireFreezeIfNeeded(TimePoint now) {
    if (frozenUntil_ != TimePoint{} && now >= frozenUntil_) {
        frozenUntil_ = TimePoint{};
        consecutiveFailures_ = 0;
    }
}

VerificationResult TagAuthStateMachine::rejectLocked(
    TimePoint now, AuthStatus status, const std::string& message,
    const SdmTapSubmission& submission, const PiccData* picc) {
    ++consecutiveFailures_;
    if (consecutiveFailures_ >= policy_.maxConsecutiveFailures) {
        frozenUntil_ = now + policy_.freezeDuration;
    }

    VerificationResult result =
        makeResult(status, message, submission, snapshotLocked(now));
    if (picc != nullptr) {
        result.counter = picc->counterValue();
        result.counterBytes = picc->counterBytes;
    }
    return result;
}

VerificationResult TagAuthStateMachine::acceptLocked(
    TimePoint now, const PiccData& picc, const SdmTapSubmission& submission) {
    hasCounter_ = true;
    lastCounter_ = picc.counterValue();
    ++acceptedTaps_;
    consecutiveFailures_ = 0;
    frozenUntil_ = TimePoint{};

    VerificationResult result = makeResult(
        AuthStatus::Accepted, "NTAG 424 DNA tap authenticated", submission,
        snapshotLocked(now));
    result.uid = picc.uid;
    result.counter = picc.counterValue();
    result.counterBytes = picc.counterBytes;
    return result;
}

VerificationResult TagAuthStateMachine::verify(const SdmTapSubmission& submission) {
    std::lock_guard<std::mutex> lock(mutex_);
    const TimePoint now = submission.receivedAt.has_value()
        ? *submission.receivedAt
        : currentTime();
    expireFreezeIfNeeded(now);

    const TagStateSnapshot currentSnapshot = snapshotLocked(now);
    if (currentSnapshot.frozen) {
        VerificationResult result = makeResult(
            AuthStatus::Frozen, "tag verification is frozen after repeated failures",
            submission, currentSnapshot);
        return result;
    }

    if (submission.uid.size() != kUidSize ||
        submission.piccCiphertext.size() != kPiccDataSize ||
        submission.providedTag.size() != kSdmTagSize) {
        return makeResult(AuthStatus::InvalidInput,
                          "submission has invalid UID, PICC ciphertext, or tag length",
                          submission, currentSnapshot);
    }

    PiccData picc;
    try {
        picc = unsealPiccData(submission.piccCiphertext, keys_.metaReadKey);
    } catch (const std::exception& error) {
        return rejectLocked(now, AuthStatus::BadPiccData,
                           std::string("PICC payload unsealing failed: ") + error.what(),
                           submission);
    }

    if (!constantTimeEqual(picc.uid, submission.uid)) {
        return rejectLocked(now, AuthStatus::UidMismatch,
                             "decrypted PICC UID does not match gateway RF UID",
                             submission, &picc);
    }

    bool macValid = false;
    try {
        macValid = verifySdmTag(keys_.fileReadKey, picc.uid, picc.counterBytes,
                                 submission.macInput, submission.providedTag,
                                 submission.truncation);
    } catch (const std::exception& error) {
        return rejectLocked(now, AuthStatus::MacMismatch,
                            std::string("SDM MAC verification failed: ") + error.what(),
                            submission, &picc);
    }

    if (!macValid) {
        return rejectLocked(now, AuthStatus::MacMismatch,
                            "truncated SDM CMAC does not match", submission, &picc);
    }

    const CounterVerdict verdict =
        evaluateCounter(snapshotLocked(now), picc.counterValue(), policy_);
    switch (verdict) {
    case CounterVerdict::Rollback:
        return rejectLocked(now, AuthStatus::CounterRollback,
                             "SDM read counter is lower than the accepted high-water mark",
                             submission, &picc);
    case CounterVerdict::Duplicate:
        return rejectLocked(now, AuthStatus::DuplicateSubmission,
                             "SDM read counter was already accepted", submission, &picc);
    case CounterVerdict::Exhausted:
        return rejectLocked(now, AuthStatus::CounterExhausted,
                             "SDM read counter or acceptance quota is exhausted",
                             submission, &picc);
    case CounterVerdict::Accept:
        break;
    }

    return acceptLocked(now, picc, submission);
}

void InMemoryTagKeyProvider::registerKeys(const Bytes& uid, TagKeys keys) {
    if (uid.size() != kUidSize) {
        throw std::invalid_argument("UID must contain exactly 7 bytes");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    keysByUid_[hexEncode(uid)] = std::move(keys);
}

void InMemoryTagKeyProvider::registerHexKeys(const std::string& uidHex,
                                            const std::string& metaKeyHex,
                                            const std::string& fileKeyHex) {
    TagKeys keys;
    keys.metaReadKey = hexDecode(metaKeyHex);
    keys.fileReadKey = hexDecode(fileKeyHex);
    registerKeys(hexDecode(uidHex), std::move(keys));
}

bool InMemoryTagKeyProvider::resolveTagKeys(const Bytes& uid, TagKeys& keys) const {
    if (uid.size() != kUidSize) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = keysByUid_.find(hexEncode(uid));
    if (found == keysByUid_.end()) {
        return false;
    }
    keys = found->second;
    return true;
}

DiversifiedTagKeyProvider::DiversifiedTagKeyProvider(const Bytes& masterKey)
    : masterKey_(masterKey) {
    if (masterKey_.size() != kAes128KeySize) {
        throw std::invalid_argument("diversification master key must be 16 bytes");
    }
}

bool DiversifiedTagKeyProvider::resolveTagKeys(const Bytes& uid, TagKeys& keys) const {
    if (uid.size() != kUidSize) {
        return false;
    }
    const Bytes metaInfo = concatenate({
        Bytes{0x53U, 0x44U, 0x4DU, 0x2DU, 0x4DU, 0x45U, 0x54U, 0x41U},
        uid});
    const Bytes fileInfo = concatenate({
        Bytes{0x53U, 0x44U, 0x4DU, 0x2DU, 0x46U, 0x49U, 0x4CU, 0x45U},
        uid});
    keys.metaReadKey = aesCmac(masterKey_, metaInfo);
    keys.fileReadKey = aesCmac(masterKey_, fileInfo);
    return true;
}

Ntag424AuthService::Ntag424AuthService(std::shared_ptr<ITagKeyProvider> keyProvider,
                                       AuthPolicy policy, Clock clock)
    : keyProvider_(std::move(keyProvider)),
      policy_(policy),
      clock_(clock ? std::move(clock) : defaultClock()) {
    if (!keyProvider_) {
        throw std::invalid_argument("key provider must not be null");
    }
}

std::shared_ptr<TagAuthStateMachine> Ntag424AuthService::machineFor(
    const Bytes& uid, const TagKeys& keys) {
    const std::string uidHex = hexEncode(uid);
    std::lock_guard<std::mutex> lock(mapMutex_);
    const auto found = machines_.find(uidHex);
    if (found != machines_.end()) {
        return found->second;
    }
    auto machine = std::make_shared<TagAuthStateMachine>(keys, policy_, clock_);
    machines_.emplace(uidHex, machine);
    return machine;
}

VerificationResult Ntag424AuthService::verify(const SdmTapSubmission& submission) {
    if (submission.uid.size() != kUidSize) {
        VerificationResult result;
        result.status = AuthStatus::InvalidInput;
        result.message = "gateway RF UID must contain exactly 7 bytes";
        result.uid = submission.uid;
        return result;
    }

    TagKeys keys;
    try {
        if (!keyProvider_->resolveTagKeys(submission.uid, keys)) {
            VerificationResult result;
            result.status = AuthStatus::UnknownTag;
            result.message = "no provisioned keys for UID";
            result.uid = submission.uid;
            return result;
        }
    } catch (const std::exception& error) {
        VerificationResult result;
        result.status = AuthStatus::UnknownTag;
        result.message = std::string("key provider failure: ") + error.what();
        result.uid = submission.uid;
        return result;
    }

    return machineFor(submission.uid, keys)->verify(submission);
}

TagStateSnapshot Ntag424AuthService::snapshot(const Bytes& uid) const {
    const std::string uidHex = hexEncode(uid);
    std::shared_ptr<TagAuthStateMachine> machine;
    {
        std::lock_guard<std::mutex> lock(mapMutex_);
        const auto found = machines_.find(uidHex);
        if (found == machines_.end()) {
            return {};
        }
        machine = found->second;
    }
    return machine->snapshot();
}

void Ntag424AuthService::resetTag(const Bytes& uid) {
    const std::string uidHex = hexEncode(uid);
    std::shared_ptr<TagAuthStateMachine> machine;
    {
        std::lock_guard<std::mutex> lock(mapMutex_);
        const auto found = machines_.find(uidHex);
        if (found == machines_.end()) {
            return;
        }
        machine = found->second;
    }
    machine->reset();
}

} // namespace ntag424
