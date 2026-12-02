#include "dlms/ic_tracker.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace dlms {

IcPersistence::~IcPersistence() = default;

std::string IcScope::context_key() const {
    return "ctx=" + hex_encode(client_title) + "|" + hex_encode(server_title) +
           "|suite=" + std::to_string(suite);
}

std::string IcScope::key(Direction direction) const {
    return context_key() + "|dir=" + std::to_string(static_cast<int>(direction));
}

// ---------------------------------------------------------------------------
// MemoryIcStore
// ---------------------------------------------------------------------------

bool MemoryIcStore::load(const std::string& scope_key, std::uint32_t& high_water) {
    auto it = records_.find(scope_key);
    if (it == records_.end()) return false;
    high_water = it->second;
    return true;
}

bool MemoryIcStore::store(const std::string& scope_key, std::uint32_t high_water) {
    records_[scope_key] = high_water;
    return true;
}

void MemoryIcStore::clear() { records_.clear(); }

std::size_t MemoryIcStore::size() const { return records_.size(); }

// ---------------------------------------------------------------------------
// FileIcStore
// File format (one record per line, zero dependencies):
//   <scope-key> <decimal-ic>
// Scope keys contain only hex digits, '|', '=' and letters, so whitespace
// separated parsing is unambiguous.
// ---------------------------------------------------------------------------

FileIcStore::FileIcStore(std::string path) : path_(std::move(path)) {}

FileIcStore::~FileIcStore() = default;

void FileIcStore::ensure_loaded() {
    if (loaded_) return;
    loaded_ = true;
    std::ifstream in(path_);
    if (!in.good()) return;  // absent file is a fresh store
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream iss(line);
        std::string key;
        std::uint64_t value = 0;
        if (iss >> key >> value) {
            records_[key] = static_cast<std::uint32_t>(value);
        }
    }
}

bool FileIcStore::load(const std::string& scope_key, std::uint32_t& high_water) {
    ensure_loaded();
    auto it = records_.find(scope_key);
    if (it == records_.end()) return false;
    high_water = it->second;
    return true;
}

bool FileIcStore::write_all() {
    std::ofstream out(path_, std::ios::trunc);
    if (!out.good()) return false;
    for (const auto& [key, value] : records_) {
        out << key << ' ' << static_cast<std::uint64_t>(value) << '\n';
    }
    out.flush();
    return out.good();
}

bool FileIcStore::store(const std::string& scope_key, std::uint32_t high_water) {
    ensure_loaded();
    records_[scope_key] = high_water;
    return write_all();
}

// ---------------------------------------------------------------------------
// IcTracker
// ---------------------------------------------------------------------------

IcTracker::IcTracker(IcPersistence* persistence) {
    if (persistence) {
        persistence_ = persistence;
    } else {
        owned_memory_ = std::make_unique<MemoryIcStore>();
        persistence_ = owned_memory_.get();
    }
}

bool IcTracker::lookup(const std::string& key, std::uint32_t& value) const {
    auto cache_it = cache_.find(key);
    if (cache_it != cache_.end()) {
        value = cache_it->second;
        return true;
    }
    if (persistence_->load(key, value)) {
        cache_[key] = value;
        return true;
    }
    return false;
}

Status IcTracker::check(const IcScope& scope, Direction direction,
                       std::uint32_t ic) const {
    if (ic == kIcSaturation) {
        return fail_status(ErrorCode::IcSaturation,
                           "Invocation Counter 0xFFFFFFFF is the saturation sentinel; "
                           "monotonic advance would wrap to 0 and enable replay");
    }

    const std::string key = scope.key(direction);
    std::uint32_t previous = 0;
    if (lookup(key, previous)) {
        if (ic == previous) {
            return fail_status(ErrorCode::IcDuplicate,
                               "duplicate Invocation Counter " + std::to_string(ic) +
                                   " for " + key + " (replay)");
        }
        if (ic < previous) {
            return fail_status(ErrorCode::IcRollback,
                               "Invocation Counter rollback: received " + std::to_string(ic) +
                                   " < high-water " + std::to_string(previous) + " for " + key);
        }
    }
    return ok_status();
}

Status IcTracker::commit(const IcScope& scope, Direction direction,
                         std::uint32_t ic) {
    const std::string key = scope.key(direction);
    cache_[key] = ic;
    if (!persistence_->store(key, ic)) {
        return fail_status(ErrorCode::PersistenceError,
                           "failed to persist Invocation Counter high-water for " + key);
    }
    return ok_status();
}

Status IcTracker::check_and_commit(const IcScope& scope, Direction direction,
                                  std::uint32_t ic) {
    Status checked = check(scope, direction, ic);
    if (!checked.ok()) return checked;
    return commit(scope, direction, ic);
}

std::optional<std::uint32_t> IcTracker::high_water(const IcScope& scope,
                                                 Direction direction) const {
    std::uint32_t value = 0;
    if (lookup(scope.key(direction), value)) return value;
    return std::nullopt;
}

}  // namespace dlms
