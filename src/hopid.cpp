#include "gsb/hopid.hpp"

namespace gsb {

HopIdAllocator::HopIdAllocator() {
    // HopID 0 is the control channel; mark nothing special here because the
    // range checks reject 0 and allocate() only scans 8..15.
    used_.fill(false);
}

Result<int> HopIdAllocator::allocate() {
    for (int id = kFirstPcieHopId; id <= kLastPcieHopId; ++id) {
        if (!used_[static_cast<std::size_t>(id)]) {
            used_[static_cast<std::size_t>(id)] = true;
            next_search_ = id + 1;
            return Result<int>::success(id);
        }
    }
    return Result<int>::failure(Error::HopPoolExhausted);
}

Status HopIdAllocator::allocateSpecific(int hop_id) {
    if (hop_id == kControlHopId) {
        return Status::failure(Error::HopIdReserved);
    }
    if (hop_id < kFirstPcieHopId || hop_id > kLastPcieHopId) {
        return Status::failure(Error::HopIdOutOfRange);
    }
    if (used_[static_cast<std::size_t>(hop_id)]) {
        return Status::failure(Error::HopIdAlreadyAllocated);
    }
    used_[static_cast<std::size_t>(hop_id)] = true;
    return Status::success();
}

Status HopIdAllocator::release(int hop_id) {
    if (hop_id == kControlHopId) {
        return Status::failure(Error::HopIdReserved);
    }
    if (hop_id < kFirstPcieHopId || hop_id > kLastPcieHopId) {
        return Status::failure(Error::HopIdOutOfRange);
    }
    if (!used_[static_cast<std::size_t>(hop_id)]) {
        return Status::failure(Error::HopIdNotAllocated);
    }
    used_[static_cast<std::size_t>(hop_id)] = false;
    return Status::success();
}

bool HopIdAllocator::isAllocated(int hop_id) const {
    if (hop_id < 0 || hop_id >= static_cast<int>(used_.size())) return false;
    return used_[static_cast<std::size_t>(hop_id)];
}

int HopIdAllocator::allocatedCount() const {
    int count = 0;
    for (int id = kFirstPcieHopId; id <= kLastPcieHopId; ++id) {
        if (used_[static_cast<std::size_t>(id)]) ++count;
    }
    return count;
}

std::vector<int> HopIdAllocator::allocatedIds() const {
    std::vector<int> ids;
    for (int id = kFirstPcieHopId; id <= kLastPcieHopId; ++id) {
        if (used_[static_cast<std::size_t>(id)]) ids.push_back(id);
    }
    return ids;
}

void HopIdAllocator::reset() {
    used_.fill(false);
    next_search_ = kFirstPcieHopId;
}

} // namespace gsb
