#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "gpon/gem_cipher.hpp"
#include "gpon/key_manager.hpp"
#include "gpon/key_source.hpp"
#include "gpon/ploam.hpp"
#include "gpon/port_policy.hpp"
#include "gpon/result.hpp"
#include "gpon/superframe.hpp"

namespace gponsec {

// Direction of a PLOAM message as seen by the local TC stack.
enum class PloamDirection : uint8_t {
    Downstream, // OLT -> ONU (carried in PLOAMd)
    Upstream    // ONU -> OLT (carried in PLOAMu)
};

enum class EngineRole : uint8_t {
    Olt,
    Onu
};

struct EngineConfig {
    EngineRole role = EngineRole::Onu;

    // ONU role: this ONU's assigned ONU-ID (PLOAMd addressing filter).
    // OLT role: the ONU-ID of the peer ONU session handled by this engine.
    uint8_t onuId = 0;

    SfcPolicy sfcPolicy{};

    // Entropy source for ONU-generated keys. Inject a hardware TRNG / FIPS
    // RNG in production; the deterministic source is used by tests/demo.
    KeyGenerator keyGenerator = defaultKeyGenerator();

    // Number of frames the OLT leaves between sending Key_Switching_Time and
    // the target activation frame.
    uint32_t switchLeadFrames = 8;
};

// Embeddable GPON link-security engine.
//
// Typical TC-layer integration per GTC frame:
//   1. feed the Ident SFC to beginGtcFrame() (monotonic/replay gate and
//      key activation at the scheduled switch frame);
//   2. feed the PLOAMd/PLOAMu field bytes to handlePloamRaw() and transmit
//      the returned messages (key fragments / switch-time / ACKs), repeating
//      key-management messages three times per G.984.3 redundancy;
//   3. for every GEM frame, call encryptGemPayload() (OLT TX) or
//      decryptGemPayload() (ONU RX) with the port id and counter context.
//
// The engine is single-threaded by design (the TC scheduler context); no
// dynamic registration or global state is required.
class GponSecurityEngine {
public:
    explicit GponSecurityEngine(EngineConfig config = EngineConfig{});

    const EngineConfig& config() const { return config_; }

    SuperframeMonitor& superframeMonitor() { return sfcMonitor_; }
    const SuperframeMonitor& superframeMonitor() const { return sfcMonitor_; }
    GemPortPolicy& portPolicy() { return portPolicy_; }
    const GemPortPolicy& portPolicy() const { return portPolicy_; }
    KeyActivationManager& keyManager() { return keyManager_; }
    const KeyActivationManager& keyManager() const { return keyManager_; }

    // Provision a GEM port and its security disposition.
    void provisionPort(uint16_t portId, PortSecurity security = PortSecurity::Encrypted);

    // SFC gate only (no key activation). Returns the decision; rejected
    // verdicts must cause the TC layer to drop the frame.
    SfcDecision observeSuperframe(uint32_t sfc);

    // Per-frame boundary hook: validates the SFC and promotes the pending key
    // when the frame equals the scheduled Key_Switching_Time target. The
    // data cipher is rekeyed to the active key after a switch.
    Result<KeySwitchEvent> beginGtcFrame(uint32_t sfc);

    // PLOAM ingress at message level. Returns zero or more PLOAM messages the
    // local stack must transmit (ONU key fragments / ACKs).
    Result<std::vector<ploam::Message>> handlePloam(const ploam::Message& message,
                                                      PloamDirection direction);

    // PLOAM ingress from the raw 13-octet PLOAM field; verifies CRC-8.
    Result<std::vector<ploam::Message>> handlePloamRaw(const uint8_t* raw13,
                                                         PloamDirection direction);

    // OLT: initiate a key exchange; the returned Request_Key must be sent
    // (three copies for redundancy).
    Result<ploam::Message> oltStartKeyExchange(uint8_t requestId = 0);

    // OLT: arm the switch at `targetSfc`; pass UINT32_MAX to choose
    // currentSfc + configured lead automatically. Returns the
    // Key_Switching_Time message to transmit (three copies).
    Result<ploam::Message> oltScheduleKeySwitch(uint32_t currentSfc,
                                                uint32_t targetSfc = UINT32_MAX);

    // Data plane. CTR is symmetric; the two methods express the TX/RX role and
    // share the same synchronization/counter logic.
    Result<std::vector<uint8_t>> encryptGemPayload(uint16_t portId,
                                                     const uint8_t* payload,
                                                     size_t length,
                                                     const GemCounterContext& context);
    Result<std::vector<uint8_t>> decryptGemPayload(uint16_t portId,
                                                     const uint8_t* payload,
                                                     size_t length,
                                                     const GemCounterContext& context);
    Result<std::vector<uint8_t>> cryptGemPayload(uint16_t portId,
                                                   const uint8_t* payload,
                                                   size_t length,
                                                   const GemCounterContext& context);

    Result<std::vector<uint8_t>> encryptGemPayload(uint16_t portId,
                                                     const std::vector<uint8_t>& payload,
                                                     const GemCounterContext& context);
    Result<std::vector<uint8_t>> decryptGemPayload(uint16_t portId,
                                                     const std::vector<uint8_t>& payload,
                                                     const GemCounterContext& context);

    uint64_t zeroizationCount() const { return keyManager_.zeroizationCount(); }

private:
    Result<std::vector<uint8_t>> cryptChecked(uint16_t portId,
                                               const uint8_t* payload,
                                               size_t length,
                                               const GemCounterContext& context);
    void syncDataCipherToActiveKey();
    bool addressedToThisEngine(const ploam::Message& message, PloamDirection direction) const;
    Result<std::vector<ploam::Message>> handleOnuDownstreamKeyRequest(const ploam::Message& message);
    Result<std::vector<ploam::Message>> handleOltUpstreamKeyFragment(const ploam::Message& message);
    Result<std::vector<ploam::Message>> handleOnuDownstreamSwitchTime(const ploam::Message& message);
    Result<std::vector<ploam::Message>> handleEncryptedPortId(const ploam::Message& message);

    EngineConfig config_;
    SuperframeMonitor sfcMonitor_;
    GemPortPolicy portPolicy_;
    KeyActivationManager keyManager_;
    GemPayloadCipher dataCipher_;
    uint32_t lastObservedSfc_ = 0;
    bool hasObservedSfc_ = false;
};

// Repeats a logical PLOAM message `copies` times for G.984.3 redundancy.
std::vector<ploam::Message> repeatPloam(const ploam::Message& message, unsigned copies);

} // namespace gponsec
