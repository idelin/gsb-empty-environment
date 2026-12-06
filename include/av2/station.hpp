#pragma once

#include "av2/common.hpp"
#include "av2/frame.hpp"
#include "av2/nonce.hpp"
#include "av2/set_key.hpp"

#include <cstdint>

namespace av2 {

struct StationConfig {
    Nid nid{};
    std::uint16_t ccoTei = 0;
    NonceGenerator nonceSource{};
};

class StationSecurity {
 public:
    explicit StationSecurity(const StationConfig& config);
    ~StationSecurity();

    StationSecurity(const StationSecurity&) = delete;
    StationSecurity& operator=(const StationSecurity&) = delete;

    std::uint32_t issueChallenge();

    SetKeyStatus handleSetKeyRequest(const Bytes& message,
                                     std::uint16_t sourceCcoTei,
                                     Bytes& confirmMessage);

    SetKeyStatus confirmSetKey();
    void abortPendingSetKey();

    bool hasPendingSetKey() const noexcept;
    bool hasTemporaryNmk() const noexcept;

    FrameResult openFrame(std::uint16_t staTei,
                          const Bytes& frame,
                          Bytes& plaintext);
    bool sealFrame(std::uint16_t staTei,
                   std::uint8_t eks,
                   std::uint32_t pks,
                   const Bytes& plaintext,
                   const Iv& iv,
                   Bytes& frame) const;
    bool allocateTxPks(std::uint16_t staTei,
                       std::uint8_t eks,
                       std::uint32_t& pks) noexcept;

    bool slotLoaded(std::uint8_t eks) const noexcept;
    bool isSlotZeroized(std::uint8_t eks) const noexcept;
    bool secureMode() const noexcept;
    std::uint8_t activeEks() const noexcept;
    const Nid& nid() const noexcept;
    FramePlane& framePlane() noexcept;
    const FramePlane& framePlane() const noexcept;

 private:
    struct PendingSetKey {
        ~PendingSetKey() {
            secureZero(targetKey.data(), targetKey.size());
            secureZero(temporaryNmk.data(), temporaryNmk.size());
        }

        bool active = false;
        std::uint8_t keyType = 0;
        std::uint8_t eks = 0;
        Key128 targetKey{};
        Key128 temporaryNmk{};
    };

    std::uint32_t nextChallengeNonce();
    void clearPendingSetKey() noexcept;

    Nid nid_{};
    std::uint16_t ccoTei_ = 0;
    NonceGenerator nonceSource_;
    FramePlane plane_;

    std::uint32_t challengeNonce_ = 0;
    bool challengePending_ = false;
    NonceHistory challengeHistory_{};

    NonceHistory ccoNonceHistory_{};

    std::uint16_t lastPrn_ = 0;
    std::uint16_t lastPmn_ = 0;
    bool havePrn_ = false;
    bool havePmn_ = false;

    PendingSetKey pending_;
};

}  // namespace av2
