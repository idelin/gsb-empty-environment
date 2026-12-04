#include "tcp_ao/sne.hpp"

#include <algorithm>

namespace tcp_ao {

uint32_t SneTracker::next_sent_sne(uint32_t segment_sequence) {
    if (!wrap_flag_ && previous_sequence_ > kHalfSpace && segment_sequence < kHalfSpace) {
        ++current_sne_;
        wrap_flag_ = true;
    }

    uint32_t used_sne = current_sne_;
    if (wrap_flag_ && segment_sequence > kHalfSpace) {
        used_sne = current_sne_ - 1;
    }

    if (previous_sequence_ < kHalfSpace && segment_sequence > kHalfSpace) {
        wrap_flag_ = false;
    }

    previous_sequence_ = segment_sequence;
    return used_sne;
}

std::vector<uint32_t> SneTracker::receive_candidates(uint32_t segment_sequence) const {
    (void)segment_sequence;
    std::vector<uint32_t> candidates;
    candidates.push_back(current_sne_);
    candidates.push_back(current_sne_ + 1);
    if (current_sne_ > 0) {
        candidates.push_back(current_sne_ - 1);
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    return candidates;
}

void SneTracker::observe_verified_sne(uint32_t sne) {
    if (sne > current_sne_) {
        current_sne_ = sne;
    }
}

void SneTracker::reset() {
    current_sne_ = 0;
    previous_sequence_ = 0;
    wrap_flag_ = false;
}

bool ReplayKey::operator<(const ReplayKey& other) const {
    if (key_id != other.key_id) {
        return key_id < other.key_id;
    }
    if (sne != other.sne) {
        return sne < other.sne;
    }
    if (sequence != other.sequence) {
        return sequence < other.sequence;
    }
    return mac < other.mac;
}

ReplayGuard::ReplayGuard(std::size_t capacity) : capacity_(capacity == 0 ? 4096 : capacity) {}

bool ReplayGuard::is_replay(uint8_t key_id, uint32_t sne, uint32_t sequence, ByteView mac) const {
    ReplayKey key;
    key.key_id = key_id;
    key.sne = sne;
    key.sequence = sequence;
    if (mac.size() == key.mac.size()) {
        std::copy(mac.begin(), mac.end(), key.mac.begin());
    }
    return keys_.find(key) != keys_.end();
}

bool ReplayGuard::check_and_record(uint8_t key_id, uint32_t sne, uint32_t sequence,
                                   ByteView mac) {
    ReplayKey key;
    key.key_id = key_id;
    key.sne = sne;
    key.sequence = sequence;
    if (mac.size() == key.mac.size()) {
        std::copy(mac.begin(), mac.end(), key.mac.begin());
    }

    if (!keys_.insert(key).second) {
        return true;
    }
    insertion_order_.push_back(key);
    while (insertion_order_.size() > capacity_) {
        const ReplayKey oldest = insertion_order_.front();
        insertion_order_.pop_front();
        keys_.erase(oldest);
    }
    return false;
}

void ReplayGuard::clear() {
    keys_.clear();
    insertion_order_.clear();
}

} // namespace tcp_ao
