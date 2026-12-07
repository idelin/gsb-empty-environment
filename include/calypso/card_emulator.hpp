#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include "calypso/common.hpp"
#include "calypso/apdu.hpp"
#include "calypso/record_store.hpp"
#include "calypso/ratchet.hpp"
#include "calypso/replay.hpp"
#include "calypso/transport.hpp"

namespace calypso {

using CardChallengeRng = std::function<Bytes(std::size_t)>;

struct CardEmulatorConfig {
    Bytes serial;  // 8 bytes
    Key16 card_key{};
    RecordStore store;
    CardChallengeRng challenge_rng;
    std::optional<Byte> reported_kif;
    std::optional<Byte> reported_kvc;
};

// Reference Calypso AES-128 card endpoint used by unit tests and examples.
// It stages record mutations in a shadow store and commits the whole image
// only after a valid Close Secure Session SAM MAC.
class CalypsoCardEmulator : public IApduTransport {
public:
    explicit CalypsoCardEmulator(CardEmulatorConfig config);

    Bytes transceive(const Bytes& command_apdu) override;

    const RecordStore& committedStore() const noexcept { return committed_store_; }
    RecordStore& committedStore() noexcept { return committed_store_; }
    bool secureSessionOpen() const noexcept { return session_open_; }
    std::size_t stagedMutationCount() const noexcept { return pending_mutations_.size(); }
    const ReplayGuard& replayGuard() const noexcept { return replay_guard_; }

    Bytes lastCommandFrame() const { return last_command_; }
    Bytes lastResponseFrame() const { return last_response_; }

private:
    Bytes handleOpen(const CommandApdu& command, const Bytes& raw_frame);
    Bytes handleRecord(const CommandApdu& command, const Bytes& raw_frame);
    Bytes handleAbort(const CommandApdu& command);
    Bytes handleClose(const CommandApdu& command, const Bytes& raw_frame);
    Bytes errorResponse(std::uint16_t sw) const;
    void rollbackStagedTransaction();
    void destroySessionCrypto();

    CardEmulatorConfig config_;
    RecordStore committed_store_;
    RecordStore staged_store_;
    ReplayGuard replay_guard_;
    bool session_open_ = false;
    Key16 session_key_{};
    std::unique_ptr<SessionRatchet> ratchet_;
    std::vector<RecordMutation> pending_mutations_;
    Bytes last_command_;
    Bytes last_response_;
};

}  // namespace calypso
