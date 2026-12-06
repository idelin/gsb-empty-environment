#include "ptp_security/sequence_window.hpp"

#include <algorithm>
#include <limits>

namespace ptpsec {

SequenceWindow::SequenceWindow(std::size_t capacity)
    : capacity_(capacity == 0 ? 1 : capacity), slots_(capacity_, std::numeric_limits<std::uint64_t>::max()) {}

int SequenceWindow::moduloDistance(std::uint16_t candidate, std::uint16_t highest) {
    const std::uint16_t difference = static_cast<std::uint16_t>(candidate - highest);
    if (difference < 32768U) {
        return static_cast<int>(difference);
    }
    return static_cast<int>(difference) - 65536;
}

SequenceWindow::Check SequenceWindow::check(std::uint16_t sequence_id) const {
    if (!initialized_) {
        return Check::Accept;
    }

    const int distance = moduloDistance(sequence_id, static_cast<std::uint16_t>(highest_unwrapped_));
    if (distance <= -static_cast<int>(capacity_)) {
        return Check::OutsideWindow;
    }

    const std::uint64_t candidate_unwrapped = highest_unwrapped_ + static_cast<std::uint64_t>(distance);
    const std::size_t index = candidate_unwrapped % capacity_;
    if (slots_[index] == candidate_unwrapped) {
        return Check::Replay;
    }
    return Check::Accept;
}

void SequenceWindow::commit(std::uint16_t sequence_id) {
    if (!initialized_) {
        initialized_ = true;
        highest_unwrapped_ = sequence_id;
        slots_[sequence_id % capacity_] = sequence_id;
        return;
    }

    const int distance = moduloDistance(sequence_id, static_cast<std::uint16_t>(highest_unwrapped_));
    const std::uint64_t candidate_unwrapped = highest_unwrapped_ + static_cast<std::uint64_t>(distance);
    if (candidate_unwrapped > highest_unwrapped_) {
        highest_unwrapped_ = candidate_unwrapped;
    }
    slots_[candidate_unwrapped % capacity_] = candidate_unwrapped;
}

void SequenceWindow::reset() {
    initialized_ = false;
    highest_unwrapped_ = 0;
    std::fill(slots_.begin(), slots_.end(), std::numeric_limits<std::uint64_t>::max());
}

std::size_t SequenceWindow::capacity() const {
    return capacity_;
}

bool SequenceWindow::initialized() const {
    return initialized_;
}

bool ReplayKey::operator<(const ReplayKey& other) const {
    if (domain_number != other.domain_number) return domain_number < other.domain_number;
    if (message_type != other.message_type) return message_type < other.message_type;
    if (spp != other.spp) return spp < other.spp;
    if (source_port_identity.port_number != other.source_port_identity.port_number) {
        return source_port_identity.port_number < other.source_port_identity.port_number;
    }
    return source_port_identity.clock_identity < other.source_port_identity.clock_identity;
}

ReplayWindowRegistry::ReplayWindowRegistry(std::size_t window_capacity)
    : window_capacity_(window_capacity) {}

SequenceWindow::Check ReplayWindowRegistry::check(const ReplayKey& key,
                                                 std::uint16_t sequence_id) const {
    auto found = windows_.find(key);
    if (found == windows_.end()) {
        return SequenceWindow::Check::Accept;
    }
    return found->second.check(sequence_id);
}

void ReplayWindowRegistry::commit(const ReplayKey& key, std::uint16_t sequence_id) const {
    auto& window = windows_[key];
    if (window.capacity() != window_capacity_) {
        window = SequenceWindow(window_capacity_);
    }
    window.commit(sequence_id);
}

void ReplayWindowRegistry::reset(const ReplayKey& key) {
    auto found = windows_.find(key);
    if (found != windows_.end()) {
        found->second.reset();
    }
}

void ReplayWindowRegistry::resetAll() {
    windows_.clear();
}

} // namespace ptpsec
