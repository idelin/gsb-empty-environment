#pragma once

#include "av2/common.hpp"
#include "av2/frame.hpp"
#include "av2/nonce.hpp"
#include "av2/set_key.hpp"

#include <cstdint>
#include <map>

namespace av2 {

struct CcoConfig {
    Nid nid{};
    Key128 nmk{};
    std::uint16_t ccoTei = 0;
    NonceGenerator nonceSource{};
};

class CcoSecurity {
 public:
    explicit CcoSecurity(const CcoConfig& config);
    ~CcoSecurity();

    CcoSecurity(const CcoSecurity&) = delete;
    CcoSecurity& operator=(const CcoSecurity&) = delete;

    SetKeyStatus beginSetKeyRequest(std::uint16_t staTei,
                                    std::uint32_t staChallenge,
                                    KeyType keyType,
                                    std::uint8_t newEks,
                                    Bytes& requestMessage,
                                    const Key128* suppliedKey = nullptr);

    SetKeyStatus handleSetKeyConfirm(std::uint16_t sourceStaTei,
                                     const Bytes& message);
    void abortPendingSetKey(std::uint16_t staTei);

    bool hasPendingSetKey(std::uint16_t staTei) const noexcept;
    bool hasTemporaryNmk(std::uint16_t staTei) const noexcept;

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
    std::uint16_t ccoTei() const noexcept;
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
        std::uint32_t ccoNonce = 0;
        std::uint32_t staNonce = 0;
        std::uint16_t prn = 0;
        std::uint16_t pmn = 0;
        std::uint8_t keyType = 0;
        std::uint8_t eks = 0;
        Key128 targetKey{};
        Key128 temporaryNmk{};
    };

    std::uint32_t nextNonce();
    void nextRequestCounters(std::uint16_t& prn, std::uint16_t& pmn) noexcept;
    void clearPending(std::uint16_t staTei) noexcept;

    Nid nid_{};
    Key128 nmk_{};
    std::uint16_t ccoTei_ = 0;
    NonceGenerator nonceSource_;
    FramePlane plane_;
    std::map<std::uint16_t, PendingSetKey> pending_;
    NonceHistory nonceHistory_{};
    std::uint16_t prnCounter_ = 0;
    std::uint16_t pmnCounter_ = 0;
};

}  // namespace av2
