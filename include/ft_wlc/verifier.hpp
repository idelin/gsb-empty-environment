#pragma once

#include "ft_wlc/frame.hpp"
#include "ft_wlc/keys.hpp"
#include "ft_wlc/mic.hpp"
#include "ft_wlc/session.hpp"

namespace ft_wlc {

struct FtVerifierConfig {
    HmacSha256Callback hmac;
    Bytes rootKey;
    Bytes ssid;  // Empty means use the SSID IE carried in the frame.
    MicAlgorithm micAlgorithm = MicAlgorithm::AesCmac128;
    std::size_t ptkLength = 48;
    bool verifyMic = true;
    bool verifyPmkNameBinding = true;
    bool requireKhIds = true;
};

struct FtFrameInput {
    FtMessageKind kind = FtMessageKind::AuthRequest;
    MacAddress staMac;
    MacAddress targetBssid;

    // Either supply a complete raw management frame...
    ByteView rawFrame;

    // ...or supply the already-located IE sequence and explicit endpoints.
    ByteView ieSequence;
    ByteView ricIes;

    // Zero selects the library's stage-based sequence value.
    Byte micTransactionSequence = 0;
};

struct FtVerificationReport {
    IeSequence sequence;
    FtElements elements;
    FtMessageIdentity identity;
    FtKeySet keys;
    FtHandshakeStage stageAfter = FtHandshakeStage::Idle;
    bool micVerified = false;
    bool pmkNameVerified = false;
};

class FtRoamingVerifier {
public:
    explicit FtRoamingVerifier(FtVerifierConfig config);

    Status process(const FtFrameInput& input, FtVerificationReport& report);

    FtSessionTable& sessions() noexcept { return table_; }
    const FtSessionTable& sessions() const noexcept { return table_; }
    const FtKeyEngine& keyEngine() const noexcept { return engine_; }

private:
    FtVerifierConfig config_;
    FtKeyEngine engine_;
    FtSessionTable table_;
};

int ftMessageStageIndex(FtMessageKind kind);

}  // namespace ft_wlc
