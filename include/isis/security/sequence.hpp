#pragma once

#include "isis/security/bytes.hpp"
#include "isis/security/pdu.hpp"

#include <chrono>
#include <cstdint>
#include <map>
#include <string>

namespace isis::security {

enum class LspReplayStatus : std::uint8_t {
    AcceptedNew,
    AcceptedLifetimeUpdate,
    AcceptedPurge,
    AcceptedAfterWrap,
    Stale,
    Replay,
    WrapQuarantine,
    InvalidSequence,
};

enum class SnpReplayStatus : std::uint8_t {
    Accepted,
    Stale,
    Replay,
    InvalidSequence,
};

const char* to_string(LspReplayStatus status) noexcept;
const char* to_string(SnpReplayStatus status) noexcept;

class SequenceTracker {
public:
    explicit SequenceTracker(
        std::chrono::seconds lsp_wrap_quarantine = std::chrono::seconds(1260));

    // authentication_tag is the verified digest.  It distinguishes a modified
    // equal-sequence LSP from a legitimate lifetime-decrement refresh.
    LspReplayStatus observe_lsp(IsoLevel level,
                                const LspId& lsp_id,
                                std::uint32_t sequence,
                                std::uint16_t checksum,
                                std::uint16_t remaining_lifetime,
                                const Bytes& authentication_tag,
                                TimePoint now);

    SnpReplayStatus observe_snp(const SystemId& origin,
                                IsoLevel level,
                                PduFamily family,
                                const std::string& replay_scope,
                                const ExtendedSequence& sequence,
                                TimePoint now);

    void forget_lsp(IsoLevel level, const LspId& lsp_id) noexcept;
    void clear() noexcept;

private:
    struct LspState {
        std::uint32_t sequence = 0;
        std::uint16_t checksum = 0;
        std::uint16_t remaining_lifetime = 0;
        bool purged = false;
        Bytes authentication_tag;
        TimePoint last_accepted{};
    };

    struct SnpKey {
        SystemId origin{};
        IsoLevel level = IsoLevel::Level1;
        PduFamily family = PduFamily::Csnp;
        std::string replay_scope;

        bool operator<(const SnpKey& other) const noexcept;
    };

    std::chrono::seconds lsp_wrap_quarantine_;
    std::map<std::pair<IsoLevel, LspId>, LspState> lsp_states_;
    std::map<SnpKey, ExtendedSequence> snp_states_;
};

} // namespace isis::security
