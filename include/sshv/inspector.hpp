#ifndef SSHV_INSPECTOR_HPP
#define SSHV_INSPECTOR_HPP

#include "sshv/packet.hpp"
#include "sshv/policy.hpp"
#include "sshv/strict_kex.hpp"
#include "sshv/version.hpp"

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace sshv {

struct SessionViolation {
    Direction direction = Direction::Client;
    AlgorithmViolation violation;
};

struct InspectorConfig {
    VersionConfig version;
    FramerConfig framer;
    StrictKexConfig strict;

    // Reject KEXINITs advertising any algorithm from the disabled weak set.
    bool blockWeakAlgorithms = true;
    // Require joint Strict KEX marker negotiation by finalize(). Useful when
    // the gateway policy mandates the Terrapin defense.
    bool requireStrictKex = false;
};

// End-to-end verification point for one SSH connection: feed the raw TCP
// bytes of each direction as they arrive and the library performs version
// validation, frame validation, KEXINIT policy checks and the Strict KEX
// state machine. Post-NEWKEYS packets are encrypted, so the crypto
// termination plane reports their authenticated message type/sequence via
// observeEncrypted() for the EXT_INFO liveness check.
class HandshakeInspector {
public:
    explicit HandshakeInspector(InspectorConfig config = InspectorConfig{});

    // Feed raw TCP bytes for one direction. Returns Error::Ok while the stream
    // is progressing (including "need more bytes"); any other code is fatal
    // and the connection must be torn down.
    Error feed(Direction direction, ByteView bytes);
    Error feed(Direction direction, const std::vector<std::uint8_t>& bytes) {
        return feed(direction, ByteView(bytes));
    }
    // Convenience for tests / tools that have the version line as text.
    Error feedText(Direction direction, std::string_view text);

    // Report a decrypted post-NEWKEYS packet from the crypto plane.
    Error observeEncrypted(Direction direction, std::uint8_t messageType, std::uint32_t sequence);

    // End-of-stream / handshake completion checks: mandatory strict
    // negotiation and any outstanding EXT_INFO expectation.
    Error finalize();

    Error error() const { return fatal_; }
    bool healthy() const { return fatal_ == Error::Ok; }

    const VersionInfo& version(Direction direction) const;
    const KexInitMessage& kexInit(Direction direction) const;
    const std::vector<SessionViolation>& violations() const { return violations_; }

    const StrictKexMachine& machine() const { return machine_; }
    bool strictActive() const { return machine_.strictActive(); }
    bool newKeysSeen(Direction direction) const;
    std::uint32_t clearSequence(Direction direction) const;
    std::uint32_t postNewkeysSequence(Direction direction) const;

    // Raw bytes received for a direction after its NEWKEYS frame (encrypted
    // epoch), retained for the embedding crypto plane if needed.
    const std::vector<std::uint8_t>& postNewkeysRaw(Direction direction) const;

private:
    struct DirectionDecoder {
        VersionScanner scanner;
        PacketFramer framer;
        VersionInfo version;
        KexInitMessage kex;
        std::vector<std::uint8_t> postNewkeysRaw;
        std::uint32_t frameSequence = 0;
        bool versionDone = false;
        bool newkeysSeen = false;

        explicit DirectionDecoder(const InspectorConfig& config)
            : scanner(config.version), framer(config.framer) {}
    };

    Error drainFrames(Direction direction);
    Error fail(Error error);
    DirectionDecoder& decoder(Direction direction);
    const DirectionDecoder& decoder(Direction direction) const;

    InspectorConfig config_;
    AlgorithmPolicy policy_;
    StrictKexMachine machine_;
    std::array<DirectionDecoder, 2> decoders_;
    std::vector<SessionViolation> violations_;
    Error fatal_ = Error::Ok;
};

}  // namespace sshv

#endif  // SSHV_INSPECTOR_HPP
