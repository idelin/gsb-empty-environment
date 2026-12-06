#pragma once

#include "ntag424/sdm.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace ntag424 {

using Clock = std::function<std::chrono::steady_clock::time_point()>;
using TimePoint = std::chrono::steady_clock::time_point;

enum class AuthStatus {
    Accepted,
    InvalidInput,
    UnknownTag,
    BadPiccData,
    UidMismatch,
    MacMismatch,
    CounterRollback,
    DuplicateSubmission,
    CounterExhausted,
    Frozen
};

const char* authStatusName(AuthStatus status) noexcept;

struct AuthPolicy {
    std::size_t maxConsecutiveFailures = 5;
    std::chrono::seconds freezeDuration{300};
    std::uint32_t counterLimit = kSdmCounterMaximum;
    std::uint64_t maxAcceptedTaps = 0;
};

struct TagStateSnapshot {
    bool hasCounter = false;
    bool frozen = false;
    bool exhausted = false;
    std::uint32_t lastCounter = 0;
    std::uint64_t acceptedTaps = 0;
    std::uint32_t consecutiveFailures = 0;
    std::optional<TimePoint> frozenUntil;
};

struct VerificationResult {
    AuthStatus status = AuthStatus::InvalidInput;
    bool accepted = false;
    std::string message;
    Bytes uid;
    std::uint32_t counter = 0;
    std::array<Byte, kCounterSize> counterBytes{};
    TagStateSnapshot state;
};

enum class CounterVerdict {
    Accept,
    Rollback,
    Duplicate,
    Exhausted
};

CounterVerdict evaluateCounter(const TagStateSnapshot& state,
                               std::uint32_t incomingCounter,
                               const AuthPolicy& policy) noexcept;

class TagAuthStateMachine {
public:
    TagAuthStateMachine(TagKeys keys, AuthPolicy policy = {}, Clock clock = {});

    VerificationResult verify(const SdmTapSubmission& submission);
    TagStateSnapshot snapshot() const;
    void reset();
    void restore(const TagStateSnapshot& snapshot);

private:
    TimePoint currentTime() const;
    TagStateSnapshot snapshotLocked(TimePoint now) const;
    void expireFreezeIfNeeded(TimePoint now);
    VerificationResult rejectLocked(TimePoint now, AuthStatus status,
                                    const std::string& message,
                                    const SdmTapSubmission& submission,
                                    const PiccData* picc = nullptr);
    VerificationResult acceptLocked(TimePoint now, const PiccData& picc,
                                    const SdmTapSubmission& submission);

    mutable std::mutex mutex_;
    TagKeys keys_;
    AuthPolicy policy_;
    Clock clock_;

    bool hasCounter_ = false;
    std::uint32_t lastCounter_ = 0;
    std::uint64_t acceptedTaps_ = 0;
    std::uint32_t consecutiveFailures_ = 0;
    TimePoint frozenUntil_{};
};

class ITagKeyProvider {
public:
    virtual ~ITagKeyProvider() = default;
    virtual bool resolveTagKeys(const Bytes& uid, TagKeys& keys) const = 0;
};

class InMemoryTagKeyProvider : public ITagKeyProvider {
public:
    void registerKeys(const Bytes& uid, TagKeys keys);
    void registerHexKeys(const std::string& uidHex,
                         const std::string& metaKeyHex,
                         const std::string& fileKeyHex);
    bool resolveTagKeys(const Bytes& uid, TagKeys& keys) const override;

private:
    mutable std::mutex mutex_;
    std::map<std::string, TagKeys> keysByUid_;
};

class DiversifiedTagKeyProvider : public ITagKeyProvider {
public:
    explicit DiversifiedTagKeyProvider(const Bytes& masterKey);
    bool resolveTagKeys(const Bytes& uid, TagKeys& keys) const override;

private:
    Bytes masterKey_;
};

class Ntag424AuthService {
public:
    Ntag424AuthService(std::shared_ptr<ITagKeyProvider> keyProvider,
                       AuthPolicy policy = {}, Clock clock = {});

    VerificationResult verify(const SdmTapSubmission& submission);
    TagStateSnapshot snapshot(const Bytes& uid) const;
    void resetTag(const Bytes& uid);

private:
    std::shared_ptr<TagAuthStateMachine> machineFor(const Bytes& uid,
                                                    const TagKeys& keys);

    std::shared_ptr<ITagKeyProvider> keyProvider_;
    AuthPolicy policy_;
    Clock clock_;

    mutable std::mutex mapMutex_;
    std::map<std::string, std::shared_ptr<TagAuthStateMachine>> machines_;
};

} // namespace ntag424
