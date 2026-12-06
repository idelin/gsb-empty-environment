// Minimal end-to-end demonstration of the BACnet Clause 24 Security Wrapper
// library: provision a key generation, seal an encrypted NPDU, and open it
// on the receive side (including replay rejection).
#include <array>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "bacnet/clause24/engine.hpp"

using namespace bacnet::clause24;

namespace {

KeySet demoKey() {
    KeySet key;
    key.keyIdentifier = 0x0001;
    for (std::size_t i = 0; i < key.aesKey.size(); ++i) {
        key.aesKey[i] = static_cast<Byte>(i + 1);
    }
    for (std::size_t i = 0; i < key.hmacKey.size(); ++i) {
        key.hmacKey[i] = static_cast<Byte>(0x80 + i);
    }
    return key;
}

std::uint32_t fakeNow = 1'700'000'000u;
std::uint32_t demoClock() { return fakeNow; }

} // namespace

int main() {
    KeyRing ring(demoClock);
    if (!ring.installInitial(/*revision=*/1, demoKey()).ok()) {
        std::printf("key install failed\n");
        return 1;
    }

    EngineConfig config;
    config.clockSkewSeconds = 300;
    SecurityEngine engine(ring, demoClock, config);

    SealRequest request;
    request.keyRevision = 1;
    request.keyIdentifier = 0x0001;
    request.sourceDeviceInstance = 12345;
    request.messageId = 1;
    request.timestamp = demoClock();
    request.destination.network = 1;
    request.destination.mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    request.payload = {0x01, 0x04, 0x00, 0x05, 0x01}; // illustrative NPDU
    request.encrypt = true;
    request.authenticate = true;

    Result<Bytes> sealed = engine.seal(request);
    if (!sealed.ok()) {
        std::printf("seal failed: %s\n", errorName(sealed.error()));
        return 1;
    }
    const Bytes frame = sealed.take();
    std::printf("sealed %zu-byte Clause 24 wrapper: %s\n", frame.size(),
                toHex(ByteView(frame)).c_str());

    Result<OpenResult> opened = engine.open(ByteView(frame));
    if (!opened.ok()) {
        std::printf("open failed: %s\n", errorName(opened.error()));
        return 1;
    }
    const OpenResult& message = opened.value();
    std::printf("opened: %zu payload bytes, authenticated=%d decrypted=%d\n",
                message.payload.size(), message.authenticated ? 1 : 0,
                message.decrypted ? 1 : 0);

    Result<OpenResult> replay = engine.open(ByteView(frame));
    std::printf("replay attempt result: %s\n",
                replay.ok() ? "ACCEPTED (unexpected)" : errorName(replay.error()));
    return replay.error() == Error::MessageIdDuplicate ? 0 : 1;
}
