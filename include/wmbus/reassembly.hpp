#pragma once

#include "wmbus/types.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace wmbus {

// Identity tuple that every fragment of one reassembly group must share.
struct FragmentIdentity {
    std::array<Byte, 2> m{};
    std::array<Byte, 6> a{};
    std::uint8_t keyId = 0;
    std::uint8_t keyVersion = 0;

    std::string key() const;
    bool operator<(const FragmentIdentity& other) const;
};

struct FragmentInput {
    FragmentIdentity identity;
    std::uint16_t fid = 0; // fragment sequence number within the message
    bool moreFragments = false; // MF flag
    Bytes chunk; // already authenticated + decrypted application chunk
};

struct ReassemblyLimits {
    std::size_t maxTotalBytes = 1u << 20; // 1 MiB per reassembled message
    unsigned maxFragments = 1024;
};

struct ReassemblyOutput {
    bool complete = false;
    Bytes message; // valid when complete == true
};

// Stateful reassembler. Only authenticated, decrypted fragments are ever fed
// in by the engine. Validation happens before any cache mutation, so a rejected
// fragment can never overwrite or corrupt an authenticated group.
class FragmentReassembler {
public:
    explicit FragmentReassembler(ReassemblyLimits limits = ReassemblyLimits{});

    // Feeds one fragment. Returns Ok with complete=false while the group is
    // open, or Ok with complete=true and the assembled message on the final
    // fragment (MF=0). A lone fid=0/MF=0 fragment is returned immediately.
    Result<ReassemblyOutput> submit(const FragmentInput& fragment);

    // Drops the group for one identity (re-key / re-pair / policy reset).
    void resetIdentity(const FragmentIdentity& identity);
    void resetAll();

    std::size_t pendingGroups() const { return groups_.size(); }

private:
    struct Group {
        FragmentIdentity identity;
        std::uint16_t nextFid = 0; // next expected consecutive fragment number
        bool active = false;
        std::vector<Bytes> chunks;
        std::vector<std::pair<std::size_t, std::size_t>> intervals;
        std::size_t totalBytes = 0;
        unsigned fragmentCount = 0;
    };

    ReassemblyLimits limits_;
    std::map<std::string, Group> groups_;
};

} // namespace wmbus
