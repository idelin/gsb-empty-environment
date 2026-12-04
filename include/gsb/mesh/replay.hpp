#pragma once

#include "gsb/mesh/mesh_types.hpp"

#include <cstdint>
#include <map>
#include <set>
#include <vector>

namespace gsb::mesh {

enum class ReplayPolicy {
    // Bluetooth-style ordered source sequence: SeqAuth must be strictly greater
    // than the last accepted value for that SRC.
    StrictMonotonic,
    // Flooding monitor mode: exact repeats are rejected, while unique packets
    // arriving out of order inside the trailing window are accepted.
    DuplicateWindow
};

struct ReplayConfig {
    ReplayPolicy policy = ReplayPolicy::StrictMonotonic;
    std::uint64_t trailing_window = 64;
};

struct SourceReplayState {
    std::uint64_t high_water = 0;
    bool has_high_water = false;
    std::set<std::uint64_t> seen;
    std::vector<std::uint64_t> accepted_ledger;
};

class SeqAuthReplayEngine {
public:
    explicit SeqAuthReplayEngine(ReplayConfig config = {});

    static std::uint64_t make_seq_auth(std::uint32_t iv_index,
                                      std::uint32_t sequence_24) noexcept;

    // Checks without mutating state.
    MeshStatus check(std::uint16_t source, std::uint64_t seq_auth) const;

    // Records an authenticated and accepted SeqAuth.
    void accept(std::uint16_t source, std::uint64_t seq_auth);

    bool contains(std::uint16_t source, std::uint64_t seq_auth) const;
    const std::vector<std::uint64_t>& ledger(std::uint16_t source) const;
    void reset();
    void reset_source(std::uint16_t source);

private:
    ReplayConfig config_;
    mutable std::map<std::uint16_t, SourceReplayState> sources_;
};

} // namespace gsb::mesh
