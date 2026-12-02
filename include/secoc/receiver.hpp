#pragma once

#include "secoc/cmac.hpp"
#include "secoc/config.hpp"
#include "secoc/freshness.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace secoc {

enum class VerifyStatus : uint8_t {
    Accepted = 0,               // truncated MAC matched; cache committed per gate policy
    ReplayRejected = 1,         // MAC matched but FV duplicates the committed high-water
    MacVerificationFailed = 2,  // no candidate produced a matching truncated MAC
    UnknownDataId = 3,
    FrameTooShort = 4,
    FrameTooLong = 5,
    LayoutInvalid = 6,
    MissingCmacCallback = 7,
    CmacCallbackFailed = 8,
};

const char* verifyStatusName(VerifyStatus status);

struct VerifyResult {
    VerifyStatus status = VerifyStatus::MacVerificationFailed;
    unsigned candidatesTried = 0;   // CMAC evaluations performed (<= VerifyAttempts)
    unsigned candidateBudget = 0;    // configured VerifyAttempts
    uint64_t acceptedFv = 0;         // reconstructed FV that matched the MAC
    bool lateCandidate = false;      // MAC-valid FV below committed high-water (reordered)
    std::string reason;
};

// Per-Data-ID committed runtime state. Probing never mutates these fields;
// only a successful MAC (and the freshness gate) commits a new cache value.
struct DataIdRuntimeState {
    bool hasAuthFv = false;
    uint64_t lastAuthFv = 0;          // MAC-verified high-water full FV cache

    bool hasSyncFv = false;
    uint64_t latestSyncFv = 0;        // newest accepted Sync Message full FV

    bool hasSyncWatermark = false;
    uint64_t syncTripWatermark = 0;
    uint64_t syncResetWatermark = 0;

    uint64_t acceptedFrames = 0;
    uint64_t replayRejectedFrames = 0;
    uint64_t failedFrames = 0;
    uint64_t cmacCallCount = 0;
};

class SecOcReceiver {
public:
    explicit SecOcReceiver(const SecOcConfig& config);

    // Inject the AES-CMAC callback plus the per-Data-ID-shared key.
    void setCmacCallback(CmacCallbackFn callback, void* userContext,
                         const uint8_t* key, size_t keyLength);

    const SecOcConfig& config() const { return config_; }
    const DataIdConfig* dataIdConfig(uint16_t dataId) const;
    bool hasDataId(uint16_t dataId) const;

    // Verify one raw Secured I-PDU (CAN-FD frame, <= 64 bytes) for DataId.
    VerifyResult verifyFrame(uint16_t dataId, const uint8_t* frame, size_t frameLength);

    // Feed a received (and, in the host stack, already authenticated) Sync
    // Message carrying the full 64-bit FV. Applies Trip/Reset monotonicity.
    struct SyncResult {
        SyncVerdict verdict = SyncVerdict::UnknownDataId;
        uint64_t fullFv = 0;
        std::string reason;
    };
    SyncResult ingestSync(uint16_t dataId, uint64_t fullFv);

    const DataIdRuntimeState* state(uint16_t dataId) const;
    void resetState(uint16_t dataId);
    void resetAllStates();

private:
    DataIdRuntimeState& mutableState(uint16_t dataId);

    SecOcConfig config_;
    CmacCallbackFn cmacCallback_ = nullptr;
    void* cmacUserContext_ = nullptr;
    std::vector<uint8_t> cmacKey_;
    std::map<uint16_t, DataIdRuntimeState> states_;
};

} // namespace secoc
