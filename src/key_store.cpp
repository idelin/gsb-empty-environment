// SPDX-License-Identifier: MIT
#include "kmip_guard/key_store.hpp"

#include <atomic>
#include <algorithm>
#include <chrono>
#include <sstream>
#include <random>

namespace kmip_guard {

bool KeyStore::insert(KeyRecord record) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (records_.find(record.id) != records_.end()) return false;
    records_.emplace(record.id, std::move(record));
    return true;
}

void KeyStore::upsert(KeyRecord record) {
    std::lock_guard<std::mutex> lock(mutex_);
    records_[record.id] = std::move(record);
}

std::optional<KeyRecord> KeyStore::get(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = records_.find(id);
    if (it == records_.end()) return std::nullopt;
    return it->second;
}

bool KeyStore::contains(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return records_.find(id) != records_.end();
}

bool KeyStore::erase(const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    return records_.erase(id) > 0;
}

std::vector<std::string> KeyStore::ids() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> result;
    result.reserve(records_.size());
    for (const auto& [id, record] : records_) result.push_back(id);
    return result;
}

std::vector<KeyRecord> KeyStore::all() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<KeyRecord> result;
    result.reserve(records_.size());
    for (const auto& [id, record] : records_) result.push_back(record);
    return result;
}

size_t KeyStore::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return records_.size();
}

void KeyStore::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    records_.clear();
}

std::string generateKeyId(uint64_t nonce) {
    static std::atomic<uint64_t> counter{0};
    std::random_device rd;
    const uint64_t r1 = (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd());
    const uint64_t ts = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    std::ostringstream oss;
    oss << "k-" << std::hex << (ts ^ r1 ^ nonce ^ (++counter));
    return oss.str();
}

UsageMask enforceNonEscalatingMask(UsageMask predecessorMask, UsageMask requestedMask) {
    // Only the eight modeled bits are governed here; unknown high bits are
    // treated as escalation attempts as well.
    const UsageMask governed = kUsageMaskAll;
    const UsageMask requestedGoverned = requestedMask & governed;
    const UsageMask predecessorGoverned = predecessorMask & governed;
    const UsageMask added = requestedGoverned & ~predecessorGoverned;
    if (added != 0) {
        std::vector<UsageFlag> escalated = usageFlagsInMask(added);
        std::string names;
        for (size_t i = 0; i < escalated.size(); ++i) {
            if (i) names += ", ";
            names += usageFlagName(escalated[i]);
        }
        throw RekeyError(
            RekeyErrorKind::PrivilegeEscalation,
            "Re-key would expand Cryptographic Usage Mask on "
            "predecessor (mask=" + usageMaskToString(predecessorMask) + ") with new capability: " +
                (names.empty() ? ("0x" + [&] {
                                    static const char* d = "0123456789ABCDEF";
                                    std::string h;
                                    for (int i = 7; i >= 0; --i)
                                        h.push_back(d[(added >> (4 * i)) & 0xF]);
                                    return h;
                                }())
                               : names));
    }
    // Reject unmodeled high bits outright rather than silently carrying them.
    if ((requestedMask & ~governed) != 0) {
        throw RekeyError(RekeyErrorKind::BadParameters,
                         "Re-key requested mask contains unmodeled usage bits: 0x" +
                             [&] {
                                 static const char* d = "0123456789ABCDEF";
                                 std::string h;
                                 const UsageMask high = requestedMask & ~governed;
                                 for (int i = 7; i >= 0; --i)
                                     h.push_back(d[(high >> (4 * i)) & 0xF]);
                                 return h;
                             }());
    }
    return requestedGoverned;
}

RekeyPlan planRekey(const KeyRecord& predecessor, const RekeyOptions& options) {
    if (predecessor.id.empty()) {
        throw RekeyError(RekeyErrorKind::ObjectMissing, "cannot re-key a record without an id");
    }
    if (isTerminalState(predecessor.state)) {
        throw RekeyError(RekeyErrorKind::IllegalSourceState,
                         "cannot Re-key terminal key " + predecessor.id + " in state " +
                             keyStateName(predecessor.state));
    }

    const UsageMask effectiveMask =
        enforceNonEscalatingMask(predecessor.usageMask, options.requestedMask);

    std::string newId = options.newId.empty() ? generateKeyId(options.nonce) : options.newId;
    if (newId == predecessor.id) {
        throw RekeyError(RekeyErrorKind::DuplicateNewId,
                         "successor id must differ from predecessor id");
    }

    KeyRecord successor;
    successor.id = newId;
    successor.name = predecessor.name + "-rekey";
    successor.state = options.activateSuccessor ? KeyState::Active : KeyState::PreActive;
    successor.usageMask = effectiveMask; // never wider than the predecessor
    successor.cryptographicAlgorithm = predecessor.cryptographicAlgorithm;
    successor.cryptographicLengthBits = predecessor.cryptographicLengthBits;
    successor.initialDate = options.nowSeconds != 0 ? options.nowSeconds : predecessor.initialDate;

    // Inherit the validity window so the successor is not artificially more
    // usable than the predecessor; activation is refreshed only when requested.
    successor.activationDate = options.activateSuccessor
                                  ? (options.nowSeconds != 0 ? options.nowSeconds : predecessor.activationDate)
                                  : predecessor.activationDate;
    successor.processStartDate = predecessor.processStartDate;
    successor.protectStopDate = predecessor.protectStopDate;
    successor.deactivationDate = predecessor.deactivationDate;

    KeyMaterialGenerator generator = options.materialGenerator
                                         ? options.materialGenerator
                                         : defaultKeyMaterialGenerator;
    const size_t materialBytes = predecessor.keyMaterial.empty()
                                     ? static_cast<size_t>(std::max(16, predecessor.cryptographicLengthBits / 8))
                                     : predecessor.keyMaterial.size();
    successor.keyMaterial = generator(materialBytes, predecessor, options.nonce);

    successor.links.push_back(Link{LinkType::Previous, predecessor.id});
    successor.revision = 0;

    RekeyPlan plan;
    plan.oldId = predecessor.id;
    plan.newId = std::move(newId);
    plan.successor = std::move(successor);
    plan.effectiveMask = effectiveMask;
    return plan;
}

} // namespace kmip_guard
