#pragma once

#include "wmbus/frame.hpp"
#include "wmbus/reassembly.hpp"
#include "wmbus/replay.hpp"
#include "wmbus/types.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace wmbus {

// Embeddable Wireless M-Bus security engine for a concentrator host.
//
// Owns, per meter:
//   * the enforcement policy (mandatory mode 7 vs mode 5 allowance),
//   * the versioned AES-128 key ring (KeyID + KeyVersion + state),
//   * the 32-bit MCR replay window,
// and a shared AFL fragment reassembler keyed by device + key version.
//
// All library failures are reported via Result/Err; security rejections are
// additionally delivered to the optional event sink and retained in the
// event log for auditing.
class WmbusEngine {
public:
    WmbusEngine();
    explicit WmbusEngine(ReassemblyLimits reassemblyLimits);

    void setEventSink(EventSink sink) { eventSink_ = std::move(sink); }

    // ---- Policy and key management -------------------------------------

    // Registers a meter. `required` is the minimum enforced security level:
    // Mode7 means authentication+encryption is mandatory (mode 0 / mode 5 /
    // MAC-less AFL frames are downgrade events and rejected); Mode5 accepts
    // mode 5 and stronger mode 7 frames.
    Err registerMeter(const DeviceAddress& address,
                      SecurityMode required = SecurityMode::Mode7);

    // Provisions a 16-byte AES-128 master key under (keyId, keyVersion).
    // A newly provisioned Active key becomes the device's current key and
    // resets the MCR window and fragment cache (pairing / re-pairing).
    Err provisionKey(const DeviceAddress& address, std::uint8_t keyId,
                     std::uint8_t keyVersion, const Bytes& masterKey16,
                     KeyState state = KeyState::Active);

    Err setKeyState(const DeviceAddress& address, std::uint8_t keyId,
                    std::uint8_t keyVersion, KeyState state);
    Err revokeKey(const DeviceAddress& address, std::uint8_t keyId,
                  std::uint8_t keyVersion);

    // Explicit re-key / re-pair: provisions the new active key version and
    // clears replay + reassembly state (required after MCR wrap at 0xFFFFFFFF).
    Err rekey(const DeviceAddress& address, std::uint8_t keyId,
              std::uint8_t keyVersion, const Bytes& masterKey16);

    bool isRegistered(const DeviceAddress& address) const;
    SecurityMode requiredMode(const DeviceAddress& address) const;

    McrWindow* replayWindow(const DeviceAddress& address);
    FragmentReassembler& reassembler() { return reassembler_; }

    // ---- Transmission (concentrator -> meter, e.g. remote valve close) --

    struct SealOptions {
        SecurityMode mode = SecurityMode::Mode7;
        Byte cField = 0x44;
        Byte acc = 0x01;
        Byte status = 0x00;
        Byte tplCi = kCiTplShort; // set kCiTplLong for the long TPL marker

        // Mode 7 MCR selection. When autoMcr is true the per-device TX
        // counter is used (first value 0, incremented per frame).
        bool autoMcr = true;
        std::uint32_t mcr = 0;

        // AFL fragmentation control for a single frame.
        std::uint16_t fid = 0;
        bool moreFragments = false;

        // Key selection for mode 7 KI; (0,0) selects the current key.
        std::uint8_t keyId = 0;
        std::uint8_t keyVersion = 0;
    };

    // Builds one complete secured (or plain) frame carrying app payload with
    // default mode-7 options (auto MCR, current key, non-fragmented).
    Result<Bytes> seal(const DeviceAddress& address,
                       ByteView applicationPayload);

    // Builds one frame with explicit options.
    Result<Bytes> seal(const DeviceAddress& address, ByteView applicationPayload,
                       const SealOptions& options);

    // Splits application payload into chunks of at most chunkPlainBytes and
    // builds one frame per fragment with consecutive FID, MF set on all but
    // the last, and fresh auto-incremented MCR per fragment.
    Result<std::vector<Bytes>> sealFragmented(
        const DeviceAddress& address, ByteView applicationPayload,
        std::size_t chunkPlainBytes);

    Result<std::vector<Bytes>> sealFragmented(
        const DeviceAddress& address, ByteView applicationPayload,
        std::size_t chunkPlainBytes, const SealOptions& baseOptions);

    // ---- Reception (meter -> concentrator) ------------------------------

    struct ReceiveOutcome {
        Frame frame;
        SecurityMode mode = SecurityMode::Plain;
        std::uint32_t mcr = 0;
        std::uint16_t fid = 0;
        bool moreFragments = false;
        // complete==false: an intermediate fragment was buffered.
        // complete==true:  message holds the decrypted (and reassembled) app.
        bool complete = true;
        Bytes message;
    };

    // Parses, policy-checks, cryptographically verifies, replays-checks and
    // reassembles one wire frame. State mutations happen only after the AFL
    // MAC has been verified.
    Result<ReceiveOutcome> receive(ByteView rawFrame);

    // ---- Observability --------------------------------------------------

    const std::vector<SecurityEvent>& events() const { return events_; }
    void clearEvents() { events_.clear(); }

    std::uint64_t acceptedFrameCount() const { return acceptedFrames_; }
    std::uint64_t rejectedFrameCount() const { return rejectedFrames_; }

private:
    struct KeyRecord {
        std::uint8_t id = 0;
        std::uint8_t version = 0;
        Bytes secret;
        KeyState state = KeyState::Active;
    };

    struct DeviceContext {
        DeviceAddress address;
        SecurityMode required = SecurityMode::Mode7;
        std::vector<KeyRecord> keys;
        std::uint8_t currentKeyId = 0;
        std::uint8_t currentKeyVersion = 0;
        bool hasCurrentKey = false;
        std::uint32_t txMcr = 0;
        McrWindow mcrWindow;
    };

    DeviceContext* findDevice(const DeviceAddress& address);
    const DeviceContext* findDevice(const DeviceAddress& address) const;

    KeyRecord* resolveKey(DeviceContext& context, std::uint8_t keyId,
                          std::uint8_t keyVersion);
    const KeyRecord* resolveKey(const DeviceContext& context, std::uint8_t keyId,
                                std::uint8_t keyVersion) const;

    void emit(const SecurityEvent& event);
    void emit(EventKind kind, const DeviceAddress& address, std::uint32_t mcr,
              Err code, const std::string& detail);

    Result<Bytes> sealOne(const DeviceAddress& address,
                          ByteView applicationPayload,
                          const SealOptions& options);

    std::map<std::string, std::unique_ptr<DeviceContext>> devices_;
    FragmentReassembler reassembler_;
    EventSink eventSink_;
    std::vector<SecurityEvent> events_;
    std::uint64_t acceptedFrames_ = 0;
    std::uint64_t rejectedFrames_ = 0;
};

} // namespace wmbus
