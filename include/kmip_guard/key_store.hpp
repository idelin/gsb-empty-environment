// SPDX-License-Identifier: MIT
// In-memory managed-key registry plus the Re-key successor planner.
// The store is thread-safe at the container level; batch transactions build
// before-images through BatchSession to get rollback semantics.
#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "kmip_guard/types.hpp"

namespace kmip_guard {

class KeyStore {
public:
    bool insert(KeyRecord record); // false if an object with the same id exists
    void upsert(KeyRecord record);
    std::optional<KeyRecord> get(const std::string& id) const;
    bool contains(const std::string& id) const;
    bool erase(const std::string& id);
    std::vector<std::string> ids() const;
    std::vector<KeyRecord> all() const;
    size_t size() const;
    void clear();

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::string, KeyRecord> records_;
};

enum class RekeyErrorKind {
    ObjectMissing,
    IllegalSourceState,
    PrivilegeEscalation, // requested mask contains bits absent from predecessor
    DuplicateNewId,
    BadParameters,
};

class RekeyError : public std::runtime_error {
public:
    RekeyErrorKind kind;
    RekeyError(RekeyErrorKind kind, std::string message)
        : std::runtime_error(std::move(message)), kind(kind) {}
};

struct RekeyOptions {
    std::string newId;                       // empty => generated
    UsageMask requestedMask = kUsageMaskAll; // mask requested for successor
    int64_t nowSeconds = 0;
    bool activateSuccessor = false;          // create successor directly Active
    KeyMaterialGenerator materialGenerator;  // defaults to defaultKeyMaterialGenerator
    uint64_t nonce = 0;
};

struct RekeyPlan {
    std::string oldId;
    std::string newId;
    KeyRecord successor;
    UsageMask effectiveMask; // always a subset of the predecessor mask
};

// Core privilege invariant: the successor usage mask may only narrow the
// predecessor's mask. Any requested bit not present on the predecessor is a
// privilege-escalation attempt and is rejected before any state is touched.
UsageMask enforceNonEscalatingMask(UsageMask predecessorMask, UsageMask requestedMask);

// Validate source state and build the linked successor record (pure; does not
// touch the store). The caller applies the old/new writes atomically via a
// BatchSession or its own transaction.
RekeyPlan planRekey(const KeyRecord& predecessor, const RekeyOptions& options);

// Generate a fresh unique identifier for a successor (host may override).
std::string generateKeyId(uint64_t nonce);

} // namespace kmip_guard
