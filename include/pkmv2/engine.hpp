#pragma once

#include "pkmv2/error.hpp"
#include "pkmv2/messages.hpp"
#include "pkmv2/sources.hpp"
#include "pkmv2/window.hpp"

#include <array>
#include <bitset>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>

namespace pkmv2 {

struct EngineConfig {
    Role role = Role::Ms;
    Bytes akId;
    FixedBytes<kAes128KeySize> ak{};
    Suite suite = Suite::AesCcm128;
    std::uint64_t tekLifetimeMillis = 60ULL * 60ULL * 1000ULL;
    std::uint64_t overlapMillis = 5ULL * 60ULL * 1000ULL;
    std::size_t replayWindowBits = 64;
    std::uint32_t pnRekeyThreshold = kPnRekeyWarning;
    std::shared_ptr<Clock> clock;
    std::shared_ptr<RandomSource> random;
};

struct TekSlot {
    bool installed = false;
    std::uint8_t eks = 0;
    std::uint32_t generation = 0;
    FixedBytes<kAes128KeySize> tek{};
    std::uint64_t issuedAtMillis = 0;
    std::uint64_t expiresAtMillis = 0;
    PnWindow rxWindow;
    std::uint32_t nextTxPn = 1;
    bool pnLocked = false;

    explicit TekSlot(std::size_t windowBits = 64) : rxWindow(windowBits) {}

    void wipe();
};

struct HandshakeSession {
    ControlType lastMessage = ControlType::SaTekChallenge;
    FixedBytes<kRandomSize> bsRandom{};
    FixedBytes<kRandomSize> msRandom{};
};

struct RotationRequestState {
    std::uint32_t sequence = 0;
    std::uint8_t activeEks = 0;
};

struct SaState {
    std::uint16_t said = 0;
    Suite suite = Suite::AesCcm128;
    bool established = false;
    FixedBytes<kRandomSize> bsRandom{};
    FixedBytes<kRandomSize> msRandom{};
    std::array<std::optional<TekSlot>, 2> slots;
    std::uint8_t activeEks = 0;
    std::bitset<kEksCount> revokedEks{};
    std::bitset<kEksCount> retiredEks{};
    std::optional<HandshakeSession> handshake;
    std::optional<RotationRequestState> rotation;
    std::uint32_t installationGeneration = 0;
    std::uint32_t controlSequence = 0;
    std::uint64_t createdAtMillis = 0;
};

struct SaSnapshot {
    bool exists = false;
    bool established = false;
    std::uint16_t said = 0;
    std::uint8_t activeEks = 0;
    std::array<bool, kEksCount> revokedEks{};
    std::array<bool, kEksCount> retiredEks{};
    std::array<bool, 2> slotInstalled{};
    std::array<std::uint8_t, 2> slotEks{};
    std::array<std::uint32_t, 2> slotTxPn{};
    std::array<std::uint32_t, 2> slotRxHighest{};
};

class Pkmv2Engine {
public:
    explicit Pkmv2Engine(EngineConfig config);
    ~Pkmv2Engine();

    const EngineConfig& config() const { return config_; }
    Role role() const { return config_.role; }
    const Bytes& akId() const { return ak_.id; }

    Status startChallenge(std::uint16_t said, ControlMessage& challenge);
    Status buildKeyRequest(std::uint16_t said, ControlMessage& request);

    Status handleControl(const ControlMessage& message,
                         std::optional<ControlMessage>& reply);
    Status dispatchWire(const Bytes& wireIn, Bytes& wireOut);

    Status protect(DataFrame& frame, const Bytes& plaintext);
    Status unprotect(const DataFrame& frame, Bytes& plaintext);

    Status tick(std::uint64_t nowMillis);
    Status expireSlots();
    Status revokeEks(std::uint16_t said, std::uint8_t eks);
    Status resetSa(std::uint16_t said);

    bool hasSa(std::uint16_t said) const;
    std::size_t saCount() const;
    Status snapshot(std::uint16_t said, SaSnapshot& snapshot) const;

private:
    struct AkContext {
        Bytes id;
        FixedBytes<kAes128KeySize> ak{};
        FixedBytes<kCmacTagSize> macKey{};
        FixedBytes<kAes128KeySize> kek{};
    };

    SaState* findSa(std::uint16_t said);
    const SaState* findSa(std::uint16_t said) const;
    SaState& createSa(std::uint16_t said);

    void signControl(ControlMessage& message) const;
    bool verifyControlMac(const ControlMessage& message) const;

    Status handleChallenge(const ControlMessage& message,
                           std::optional<ControlMessage>& reply);
    Status handleRequest(const ControlMessage& message,
                         std::optional<ControlMessage>& reply);
    Status handleResponse(const ControlMessage& message,
                          std::optional<ControlMessage>& reply);
    Status handleKeyRequest(const ControlMessage& message,
                            std::optional<ControlMessage>& reply);
    Status handleKeyReply(const ControlMessage& message,
                           std::optional<ControlMessage>& reply);

    Status wrapTek(const ControlMessage& parent,
                   std::uint8_t eks,
                   const FixedBytes<kAes128KeySize>& tek,
                   TekOffer& offer) const;
    Status unwrapTek(const ControlMessage& parent,
                      const TekOffer& offer,
                      FixedBytes<kAes128KeySize>& tek) const;
    Bytes keyWrapAad(const ControlMessage& parent,
                     const TekOffer& offer) const;

    void destroySlot(std::optional<TekSlot>& slot);
    void wipeSa(SaState& sa);
    Status applyRotation(SaState& sa,
                         std::uint8_t newEks,
                         const FixedBytes<kAes128KeySize>& newTek,
                         std::uint64_t nowMillis);
    std::uint8_t nextRotationEks(const SaState& sa) const;
    Status checkTranscript(const ControlMessage& message,
                           const SaState& sa) const;
    Status findUsableSlot(SaState& sa,
                          std::uint8_t eks,
                          TekSlot*& slot);
    Status findUsableSlot(const SaState& sa,
                          std::uint8_t eks,
                          const TekSlot*& slot) const;

    EngineConfig config_;
    AkContext ak_;
    std::map<std::uint16_t, SaState> sas_;
};

class ControlDispatcher {
public:
    explicit ControlDispatcher(Pkmv2Engine& engine) : engine_(engine) {}

    Status dispatch(const Bytes& wireIn, Bytes& wireOut) {
        return engine_.dispatchWire(wireIn, wireOut);
    }

    Status dispatch(const ControlMessage& message,
                    std::optional<ControlMessage>& reply) {
        return engine_.handleControl(message, reply);
    }

private:
    Pkmv2Engine& engine_;
};

class DataPipeline {
public:
    explicit DataPipeline(Pkmv2Engine& engine) : engine_(engine) {}

    Status protect(DataFrame& frame, const Bytes& plaintext) {
        return engine_.protect(frame, plaintext);
    }

    Status unprotect(const DataFrame& frame, Bytes& plaintext) {
        return engine_.unprotect(frame, plaintext);
    }

private:
    Pkmv2Engine& engine_;
};

}  // namespace pkmv2
