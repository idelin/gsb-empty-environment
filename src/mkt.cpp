#include "tcp_ao/mkt.hpp"

namespace tcp_ao {

bool MktRegistry::add(MasterKeyTuple mkt) {
    if (!mkt.valid()) {
        return false;
    }
    mkts_[mkt.key_id] = std::move(mkt);
    return true;
}

bool MktRegistry::remove(uint8_t key_id) {
    return mkts_.erase(key_id) != 0;
}

const MasterKeyTuple* MktRegistry::find(uint8_t key_id) const {
    const auto it = mkts_.find(key_id);
    return it == mkts_.end() ? nullptr : &it->second;
}

bool MktRegistry::contains(uint8_t key_id) const {
    return mkts_.find(key_id) != mkts_.end();
}

std::size_t MktRegistry::size() const {
    return mkts_.size();
}

std::vector<uint8_t> MktRegistry::key_ids() const {
    std::vector<uint8_t> ids;
    ids.reserve(mkts_.size());
    for (const auto& entry : mkts_) {
        ids.push_back(entry.first);
    }
    return ids;
}

} // namespace tcp_ao
