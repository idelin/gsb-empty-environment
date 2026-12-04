// SPDX-License-Identifier: MIT
// Authenticated, ACL-checked batch execution with per-item atomicity,
// Stop control and journaled Undo rollback so a failed batch never leaves
// half-committed key state.
#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "kmip_guard/auth.hpp"
#include "kmip_guard/key_store.hpp"
#include "kmip_guard/policy.hpp"

namespace kmip_guard {

enum class BatchOperation {
    Activate,
    Revoke,
    Destroy,
    ReKey,
    AuthorizeUse,
};

const char* batchOperationName(BatchOperation operation) noexcept;
AclAction aclActionForBatchOperation(BatchOperation operation) noexcept;

struct BatchItemRequest {
    std::string batchItemId;
    BatchOperation operation = BatchOperation::AuthorizeUse;
    std::string objectId;

    // AuthorizeUse parameters.
    UsageFlag useOperation = UsageFlag::Sign;
    PolicyConfig policy;

    // Clock for arbitration / state stamping (0 => session clock).
    int64_t nowSeconds = 0;

    // Revoke parameters.
    RevokeReason revokeReason = RevokeReason::Unspecified;
    int64_t compromiseOccurrenceDate = kNoTimestamp;
    int64_t compromiseDate = kNoTimestamp;
    std::string revocationMessage;

    // Re-key parameters.
    RekeyOptions rekey;
};

struct ItemResult {
    std::string batchItemId;
    std::string objectId;
    bool ok = false;
    std::string errorCode;
    std::string message;
    std::string createdObjectId;
    AuthzResult authz;
};

struct BatchConfig {
    // Stop processing further items after the first failure.
    bool stopOnError = true;
    // When stopping on error, roll back every committed item in the batch.
    bool rollbackOnError = true;
};

struct BatchOutcome {
    std::vector<ItemResult> results;
    bool stopped = false;
    bool rolledBack = false;
    size_t succeededCount = 0;
    size_t failedCount = 0;
};

class BatchSession {
public:
    BatchSession(KeyStore& store,
                 AuthGateway& auth,
                 PolicyConfig defaultPolicy = PolicyConfig{},
                 int64_t clockSeconds = 0);

    // Execute one item: authenticate + ACL -> domain operation -> journaled write.
    // Failures are captured in the returned ItemResult; a failed item rolls
    // back its own writes via an internal savepoint.
    ItemResult executeItem(const BatchItemRequest& request, const Credential& credential);

    // Cooperative Stop requested by the host (or by the runner on error).
    void requestStop() noexcept { stopRequested_.store(true); }
    bool stopRequested() const noexcept { return stopRequested_.load(); }

    // Reverse all journaled writes (reverse order, before-images restored).
    void undo();
    bool hasPendingChanges() const;
    size_t journalSize() const;
    const std::vector<ItemResult>& results() const;

    int64_t resolveNow(int64_t explicitNow) const;

private:
    struct JournalEntry {
        std::string id;
        std::optional<KeyRecord> before; // nullopt => the id did not exist
    };

    void recordUpsert(const KeyRecord& record);
    void recordErase(const std::string& id);
    void rollbackTo(size_t mark);
    ItemResult failure(const BatchItemRequest& request, std::string code, std::string message);

    KeyStore& store_;
    AuthGateway& auth_;
    PolicyConfig defaultPolicy_;
    int64_t clock_;
    std::atomic<bool> stopRequested_{false};
    std::vector<JournalEntry> journal_;
    std::vector<ItemResult> results_;
    UsageArbiter arbiter_;
};

// Run a request list against a session using the Stop/rollback policy.
BatchOutcome runBatch(BatchSession& session,
                      const std::vector<BatchItemRequest>& requests,
                      const Credential& credential,
                      const BatchConfig& config = BatchConfig{});

} // namespace kmip_guard
