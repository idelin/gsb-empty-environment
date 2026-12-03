#include "isis/security/sequence.hpp"

#include "isis/security/crypto.hpp"

#include <tuple>
#include <utility>

namespace isis::security {

const char* to_string(LspReplayStatus status) noexcept
{
    switch (status) {
    case LspReplayStatus::AcceptedNew:
        return "accepted-new";
    case LspReplayStatus::AcceptedLifetimeUpdate:
        return "accepted-lifetime-update";
    case LspReplayStatus::AcceptedPurge:
        return "accepted-purge";
    case LspReplayStatus::AcceptedAfterWrap:
        return "accepted-after-wrap";
    case LspReplayStatus::Stale:
        return "stale";
    case LspReplayStatus::Replay:
        return "replay";
    case LspReplayStatus::WrapQuarantine:
        return "wrap-quarantine";
    case LspReplayStatus::InvalidSequence:
        return "invalid-sequence";
    }
    return "unknown";
}

const char* to_string(SnpReplayStatus status) noexcept
{
    switch (status) {
    case SnpReplayStatus::Accepted:
        return "accepted";
    case SnpReplayStatus::Stale:
        return "stale";
    case SnpReplayStatus::Replay:
        return "replay";
    case SnpReplayStatus::InvalidSequence:
        return "invalid-sequence";
    }
    return "unknown";
}

bool SequenceTracker::SnpKey::operator<(const SnpKey& other) const noexcept
{
    return std::tie(origin, level, family, replay_scope) <
           std::tie(other.origin, other.level, other.family,
                    other.replay_scope);
}

SequenceTracker::SequenceTracker(std::chrono::seconds lsp_wrap_quarantine)
    : lsp_wrap_quarantine_(lsp_wrap_quarantine)
{
}

LspReplayStatus SequenceTracker::observe_lsp(
    IsoLevel level,
    const LspId& lsp_id,
    std::uint32_t sequence,
    std::uint16_t checksum,
    std::uint16_t remaining_lifetime,
    const Bytes& authentication_tag,
    TimePoint now)
{
    if (sequence == 0) {
        return LspReplayStatus::InvalidSequence;
    }

    const bool purge = remaining_lifetime == 0;
    const auto key = std::make_pair(level, lsp_id);
    auto position = lsp_states_.find(key);
    if (position == lsp_states_.end()) {
        LspState state;
        state.sequence = sequence;
        state.checksum = checksum;
        state.remaining_lifetime = remaining_lifetime;
        state.purged = purge;
        state.authentication_tag = authentication_tag;
        state.last_accepted = now;
        lsp_states_.emplace(key, std::move(state));
        return LspReplayStatus::AcceptedNew;
    }

    LspState& state = position->second;
    if (sequence > state.sequence) {
        state.sequence = sequence;
        state.checksum = checksum;
        state.remaining_lifetime = remaining_lifetime;
        state.purged = purge;
        state.authentication_tag = authentication_tag;
        state.last_accepted = now;
        return LspReplayStatus::AcceptedNew;
    }

    if (sequence == state.sequence) {
        if (purge) {
            if (state.purged) {
                return LspReplayStatus::Replay;
            }
            // A purge is always newer than a live copy at the same sequence,
            // even though removing the body changes the authenticated digest.
            state.remaining_lifetime = 0;
            state.purged = true;
            state.checksum = checksum;
            state.authentication_tag = authentication_tag;
            state.last_accepted = now;
            return LspReplayStatus::AcceptedPurge;
        }

        if (state.purged) {
            return LspReplayStatus::Replay;
        }
        if (!state.authentication_tag.empty() &&
            !constant_time_equal(state.authentication_tag,
                                 authentication_tag)) {
            return LspReplayStatus::Replay;
        }
        if (state.checksum != checksum) {
            return LspReplayStatus::Replay;
        }
        if (remaining_lifetime < state.remaining_lifetime) {
            state.remaining_lifetime = remaining_lifetime;
            state.last_accepted = now;
            return LspReplayStatus::AcceptedLifetimeUpdate;
        }
        return LspReplayStatus::Replay;
    }

    if (state.sequence == 0xffffffffU) {
        const bool quarantine_elapsed =
            now >= state.last_accepted + lsp_wrap_quarantine_;
        if (sequence == 1 && quarantine_elapsed) {
            state.sequence = sequence;
            state.checksum = checksum;
            state.remaining_lifetime = remaining_lifetime;
            state.purged = purge;
            state.authentication_tag = authentication_tag;
            state.last_accepted = now;
            return LspReplayStatus::AcceptedAfterWrap;
        }
        return LspReplayStatus::WrapQuarantine;
    }

    return LspReplayStatus::Stale;
}

SnpReplayStatus SequenceTracker::observe_snp(
    const SystemId& origin,
    IsoLevel level,
    PduFamily family,
    const std::string& replay_scope,
    const ExtendedSequence& sequence,
    TimePoint /*now*/)
{
    SnpKey key{origin, level, family, replay_scope};
    auto position = snp_states_.find(key);
    if (position == snp_states_.end()) {
        snp_states_.emplace(std::move(key), sequence);
        return SnpReplayStatus::Accepted;
    }

    const ExtendedSequence& previous = position->second;
    if (sequence.essn > previous.essn) {
        // A PSN wrap of 0xffffffff -> 0 is allowed only with a new ESSN.
        position->second = sequence;
        return SnpReplayStatus::Accepted;
    }
    if (sequence.essn < previous.essn) {
        return SnpReplayStatus::Stale;
    }
    if (sequence.psn > previous.psn) {
        position->second = sequence;
        return SnpReplayStatus::Accepted;
    }
    if (sequence.psn < previous.psn) {
        return SnpReplayStatus::Stale;
    }
    return SnpReplayStatus::Replay;
}

void SequenceTracker::forget_lsp(IsoLevel level, const LspId& lsp_id) noexcept
{
    lsp_states_.erase(std::make_pair(level, lsp_id));
}

void SequenceTracker::clear() noexcept
{
    lsp_states_.clear();
    snp_states_.clear();
}

} // namespace isis::security
