#pragma once

#include "av2/common.hpp"

#include <cstdint>
#include <map>
#include <utility>

namespace av2 {

enum class FrameResult : std::uint8_t {
    Accepted = 0,
    Rejected = 1,
};

class ReplayWindow {
 public:
    bool canAccept(std::uint32_t pks) const noexcept;
    void commit(std::uint32_t pks) noexcept;
    bool accept(std::uint32_t pks) noexcept;

 private:
    std::uint32_t highest_ = 0;
    std::uint64_t bitmap_ = 0;
};

class FramePlane {
 public:
    explicit FramePlane(const Nid& nid) noexcept;
    ~FramePlane();

    FramePlane(const FramePlane&) = delete;
    FramePlane& operator=(const FramePlane&) = delete;

    FrameResult openFrame(std::uint16_t staTei,
                          const Bytes& frame,
                          Bytes& plaintext);

    bool sealFrame(std::uint16_t staTei,
                   std::uint8_t eks,
                   std::uint32_t pks,
                   const Bytes& plaintext,
                   const Iv& iv,
                   Bytes& frame) const;

    bool sealPlaintextFrame(std::uint16_t staTei,
                            std::uint32_t pks,
                            const Bytes& payload,
                            Bytes& frame) const;

    bool allocateTxPks(std::uint16_t staTei,
                       std::uint8_t eks,
                       std::uint32_t& pks) noexcept;

    bool installKey(std::uint8_t eks, const Key128& key) noexcept;
    void removeKey(std::uint8_t eks) noexcept;

    bool slotLoaded(std::uint8_t eks) const noexcept;
    bool isSlotZeroized(std::uint8_t eks) const noexcept;
    bool secureMode() const noexcept;
    bool hasActiveKey() const noexcept;
    std::uint8_t activeEks() const noexcept;

    const Nid& nid() const noexcept;

 private:
    struct Slot {
        bool loaded = false;
        Key128 key{};
    };

    struct TxSequence {
        std::uint32_t last = 0;
    };

    ReplayWindow& replayWindow(std::uint16_t staTei, std::uint8_t eks);

    Nid nid_{};
    std::array<Slot, kEksSlotCount> slots_{};
    std::map<std::pair<std::uint16_t, std::uint8_t>, ReplayWindow> windows_;
    std::map<std::pair<std::uint16_t, std::uint8_t>, TxSequence> txSequences_;
    bool secureMode_ = false;
    std::uint8_t activeEks_ = kPlaintextEks;
};

}  // namespace av2
