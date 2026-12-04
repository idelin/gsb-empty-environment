#include "gsb/mesh/replay.hpp"

namespace gsb::mesh {

SeqAuthReplayEngine::SeqAuthReplayEngine(ReplayConfig config)
    : config_(config) {}

std::uint64_t SeqAuthReplayEngine::make_seq_auth(std::uint32_t iv_index,
                                                std::uint32_t sequence_24) noexcept {
    return (static_cast<std::uint64_t>(iv_index) << 24) |
           (sequence_24 & 0xFFFFFFu);
}

MeshStatus SeqAuthReplayEngine::check(std::uint16_t source,
                                     std::uint64_t seq_auth) const {
    auto it = sources_.find(source);
    if (it == sources_.end()) {
        return MeshStatus::Ok;
    }

    const SourceReplayState& state = it->second;
    if (state.seen.find(seq_auth) != state.seen.end()) {
        return MeshStatus::Replay;
    }

    if (!state.has_high_water) {
        return MeshStatus::Ok;
    }

    if (config_.policy == ReplayPolicy::StrictMonotonic) {
        if (seq_auth <= state.high_water) {
            return MeshStatus::Replay;
        }
    } else if (seq_auth < state.high_water &&
               state.high_water - seq_auth > config_.trailing_window) {
        return MeshStatus::Replay;
    }

    return MeshStatus::Ok;
}

void SeqAuthReplayEngine::accept(std::uint16_t source, std::uint64_t seq_auth) {
    SourceReplayState& state = sources_[source];
    state.seen.insert(seq_auth);
    state.accepted_ledger.push_back(seq_auth);
    if (!state.has_high_water || seq_auth > state.high_water) {
        state.high_water = seq_auth;
        state.has_high_water = true;
    }
}

bool SeqAuthReplayEngine::contains(std::uint16_t source,
                                  std::uint64_t seq_auth) const {
    auto it = sources_.find(source);
    return it != sources_.end() &&
           it->second.seen.find(seq_auth) != it->second.seen.end();
}

const std::vector<std::uint64_t>& SeqAuthReplayEngine::ledger(
    std::uint16_t source) const {
    return sources_[source].accepted_ledger;
}

void SeqAuthReplayEngine::reset() {
    sources_.clear();
}

void SeqAuthReplayEngine::reset_source(std::uint16_t source) {
    sources_.erase(source);
}

} // namespace gsb::mesh
