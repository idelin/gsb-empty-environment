#pragma once

#include "tcp_ao/crypto.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace tcp_ao {

struct MasterKeyTuple {
    uint8_t key_id = 0;
    uint8_t rnext_key_id = 0;
    std::vector<uint8_t> master_key;
    MacAlgorithm algorithm = MacAlgorithm::HmacSha1_96;

    // RFC 5925 MKT option flag. When false, every TCP option except TCP-AO
    // is skipped while building the MAC input; TCP-AO itself remains covered
    // with its MAC field zeroed.
    bool include_other_options = true;

    bool valid() const {
        return !master_key.empty() &&
               (algorithm == MacAlgorithm::HmacSha1_96 ||
                algorithm == MacAlgorithm::Aes128Cmac_96);
    }
};

class MktRegistry {
public:
    bool add(MasterKeyTuple mkt);
    bool remove(uint8_t key_id);
    const MasterKeyTuple* find(uint8_t key_id) const;
    bool contains(uint8_t key_id) const;
    std::size_t size() const;
    std::vector<uint8_t> key_ids() const;
    const std::map<uint8_t, MasterKeyTuple>& all() const { return mkts_; }

private:
    std::map<uint8_t, MasterKeyTuple> mkts_;
};

} // namespace tcp_ao
