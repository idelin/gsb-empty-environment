// SPDX-License-Identifier: MIT
#include "kmip_guard/batch.hpp"

#include "kmip_guard/state_machine.hpp"

#include <ctime>
#include <exception>

namespace kmip_guard {

const char* batchOperationName(BatchOperation operation) noexcept {
    switch (operation) {
        case BatchOperation::Activate:     return "Activate";
        case BatchOperation::Revoke:       return "Revoke";
        case BatchOperation::Destroy:       return "Destroy";
        case BatchOperation::ReKey:        return "ReKey";
        case BatchOperation::AuthorizeUse: return "AuthorizeUse";
    }
    return "Unknown";
}

AclAction aclActionForBatchOperation(BatchOperation operation) noexcept {
    switch (operation) {
        case BatchOperation::Activate:     return AclAction::Activate;
        case BatchOperation::Revoke:       return AclAction::Revoke;
        case BatchOperation::Destroy:       return AclAction::Destroy;
        case BatchOperation::ReKey:        return AclAction::ReKey;
        case BatchOperation::AuthorizeUse: return AclAction::Use;
    }
    return AclAction::Read;
}

BatchSession::BatchSession(KeyStore& store,
                           AuthGateway& auth,
                           PolicyConfig defaultPolicy,
                           int64_t clockSeconds)
    : store_(store), auth_(auth), defaultPolicy_(defaultPolicy),
      clock_(clockSeconds != 0
                 ? clockSeconds
                 : static_cast<int64_t>(std::time(nullptr))) {}

int64_t BatchSession::resolveNow(int64_t explicitNow) const {
    return explicitNow != 0 ? explicitNow : clock_;
}

ItemResult BatchSession::failure(const BatchItemRequest& request,
                                std::string code,
                                std::string message) {
    ItemResult result;
    result.batchItemId = request.batchItemId;
    result.objectId = request.objectId;
    result.ok = false;
    result.errorCode = std::move(code);
    result.message = std::move(message);
    results_.push_back(result);
    return result;
}

void BatchSession::recordUpsert(const KeyRecord& record) {
    journal_.push_back(JournalEntry{record.id, store_.get(record.id)});
    store_.upsert(record);
}

void BatchSession::recordErase(const std::string& id) {
    journal_.push_back(JournalEntry{id, store_.get(id)});
    store_.erase(id);
}

void BatchSession::rollbackTo(size_t mark) {
    while (journal_.size() > mark) {
        JournalEntry entry = std::move(journal_.back());
        journal_.pop_back();
        if (entry.before.has_value()) {
            store_.upsert(*entry.before);
        } else {
            store_.erase(entry.id);
        }
    }
}

void BatchSession::undo() {
    rollbackTo(0);
}

bool BatchSession::hasPendingChanges() const { return !journal_.empty(); }
size_t BatchSession::journalSize() const { return journal_.size(); }
const std::vector<ItemResult>& BatchSession::results() const { return results_; }

ItemResult BatchSession::executeItem(const BatchItemRequest& request,
                                    const Credential& credential) {
    const size_t savepoint = journal_.size();

    // 1) Host authentication + per-object ACL.
    const GateResult gate =
        auth_.gate(credential, request.objectId, aclActionForBatchOperation(request.operation));
    if (!gate.ok) {
        return failure(request, gate.errorCode, gate.message);
    }

    try {
        switch (request.operation) {
            case BatchOperation::AuthorizeUse: {
                std::optional<KeyRecord> record = store_.get(request.objectId);
                if (!record) {
                    return failure(request, "OBJECT_NOT_FOUND",
                                   "object '" + request.objectId + "' not found");
                }
                const int64_t now = resolveNow(request.nowSeconds);
                const AuthzResult authz =
                    arbiter_.authorize(*record, request.useOperation, now, request.policy);
                ItemResult result;
                result.batchItemId = request.batchItemId;
                result.objectId = request.objectId;
                result.authz = authz;
                if (!authz.allowed) {
                    result.ok = false;
                    result.errorCode = denyReasonName(authz.reason);
                    result.message = authz.message;
                    results_.push_back(result);
                    return result;
                }
                result.ok = true;
                result.errorCode = "";
                result.message = "authorized";
                results_.push_back(result);
                return result;
            }

            case BatchOperation::Activate: {
                std::optional<KeyRecord> found = store_.get(request.objectId);
                if (!found) return failure(request, "OBJECT_NOT_FOUND",
                                          "object '" + request.objectId + "' not found");
                KeyRecord record = std::move(*found);
                LifecycleMachine::activate(record, resolveNow(request.nowSeconds));
                recordUpsert(record);
                ItemResult result;
                result.batchItemId = request.batchItemId;
                result.objectId = request.objectId;
                result.ok = true;
                result.message = "activated";
                results_.push_back(result);
                return result;
            }

            case BatchOperation::Revoke: {
                std::optional<KeyRecord> found = store_.get(request.objectId);
                if (!found) return failure(request, "OBJECT_NOT_FOUND",
                                          "object '" + request.objectId + "' not found");
                KeyRecord record = std::move(*found);
                LifecycleMachine::revoke(record, request.revokeReason,
                                         resolveNow(request.nowSeconds),
                                         request.compromiseOccurrenceDate,
                                         request.compromiseDate,
                                         request.revocationMessage);
                recordUpsert(record);
                ItemResult result;
                result.batchItemId = request.batchItemId;
                result.objectId = request.objectId;
                result.ok = true;
                result.message = std::string("revoked -> ") +
                                 keyStateName(revokeTargetState(request.revokeReason));
                results_.push_back(result);
                return result;
            }

            case BatchOperation::Destroy: {
                std::optional<KeyRecord> found = store_.get(request.objectId);
                if (!found) return failure(request, "OBJECT_NOT_FOUND",
                                          "object '" + request.objectId + "' not found");
                KeyRecord record = std::move(*found);
                LifecycleMachine::destroy(record, resolveNow(request.nowSeconds));
                recordUpsert(record);
                ItemResult result;
                result.batchItemId = request.batchItemId;
                result.objectId = request.objectId;
                result.ok = true;
                result.message = std::string("destroyed -> ") + keyStateName(record.state);
                results_.push_back(result);
                return result;
            }

            case BatchOperation::ReKey: {
                std::optional<KeyRecord> found = store_.get(request.objectId);
                if (!found) return failure(request, "OBJECT_NOT_FOUND",
                                          "predecessor '" + request.objectId + "' not found");
                KeyRecord predecessor = std::move(*found);

                RekeyOptions options = request.rekey;
                if (options.nowSeconds == 0) options.nowSeconds = resolveNow(request.nowSeconds);

                // Pure planning validates the no-privilege-escalation invariant
                // and builds the successor before any store mutation.
                RekeyPlan plan = planRekey(predecessor, options);
                if (!plan.newId.empty() && store_.contains(plan.newId)) {
                    return failure(request, "DUPLICATE_NEW_ID",
                                   "successor id '" + plan.newId + "' already exists");
                }

                predecessor.addLink(Link{LinkType::Next, plan.newId});
                recordUpsert(predecessor);
                recordUpsert(plan.successor);

                ItemResult result;
                result.batchItemId = request.batchItemId;
                result.objectId = request.objectId;
                result.ok = true;
                result.createdObjectId = plan.newId;
                result.message = "re-keyed; successor " + plan.newId +
                                 " mask=" + usageMaskToString(plan.effectiveMask);
                results_.push_back(result);
                return result;
            }
        }
    } catch (const LifecycleError& error) {
        rollbackTo(savepoint);
        const char* code = error.kind == LifecycleErrorKind::InvalidRevocationDates
                               ? "INVALID_REVOCATION_DATES"
                               : "ILLEGAL_TRANSITION";
        return failure(request, code, error.what());
    } catch (const RekeyError& error) {
        rollbackTo(savepoint);
        const char* code = "REKEY_FAILED";
        switch (error.kind) {
            case RekeyErrorKind::PrivilegeEscalation: code = "MASK_ESCALATION"; break;
            case RekeyErrorKind::IllegalSourceState:  code = "REKEY_SOURCE_STATE"; break;
            case RekeyErrorKind::DuplicateNewId:      code = "DUPLICATE_NEW_ID"; break;
            case RekeyErrorKind::BadParameters:        code = "BAD_PARAMETERS"; break;
            case RekeyErrorKind::ObjectMissing:       code = "OBJECT_NOT_FOUND"; break;
        }
        return failure(request, code, error.what());
    } catch (const std::exception& error) {
        rollbackTo(savepoint);
        return failure(request, "INTERNAL_ERROR", error.what());
    }
    return failure(request, "UNHANDLED_OPERATION", "unreachable");
}

BatchOutcome runBatch(BatchSession& session,
                      const std::vector<BatchItemRequest>& requests,
                      const Credential& credential,
                      const BatchConfig& config) {
    BatchOutcome outcome;
    outcome.results.reserve(requests.size());

    for (const BatchItemRequest& request : requests) {
        if (session.stopRequested()) {
            ItemResult skipped;
            skipped.batchItemId = request.batchItemId;
            skipped.objectId = request.objectId;
            skipped.ok = false;
            skipped.errorCode = "STOPPED";
            skipped.message = "batch Stop requested before item execution";
            outcome.results.push_back(skipped);
            outcome.failedCount++;
            outcome.stopped = true;
            continue;
        }

        ItemResult result = session.executeItem(request, credential);
        outcome.results.push_back(result);
        if (result.ok) {
            outcome.succeededCount++;
        } else {
            outcome.failedCount++;
            if (config.stopOnError) {
                session.requestStop();
                outcome.stopped = true;
                if (config.rollbackOnError) {
                    session.undo();
                    outcome.rolledBack = true;
                }
                break;
            }
        }
    }
    return outcome;
}

} // namespace kmip_guard
