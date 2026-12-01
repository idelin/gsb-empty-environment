package chaos

import (
	"context"
	"fmt"
)

// Hook is the platform integration point for fault injection and recovery.
//
// Rollback implementations MUST be idempotent with respect to
// idempotencyKey: retries with the same key (and any duplicate delivery)
// must be safe and must report success once the fault has been removed.
// Both methods should honor the passed context so deadlines can interrupt
// a stuck platform call.
type Hook interface {
	// Inject applies the action to the target. It must return nil only when
	// the fault is actually active and therefore needs a later Rollback.
	Inject(ctx context.Context, target Target, action Action) error
	// Rollback removes the action from the target. The key is stable for the
	// lifetime of one applied injection and is reused across retries.
	Rollback(ctx context.Context, target Target, action Action, idempotencyKey string) error
}

// HookFunc adapts plain functions to the Hook interface. Nil functions are
// treated as successful no-ops, which is useful for tests and dry runs.
type HookFunc struct {
	InjectFn   func(context.Context, Target, Action) error
	RollbackFn func(context.Context, Target, Action, string) error
}

// Inject implements Hook.
func (h HookFunc) Inject(ctx context.Context, target Target, action Action) error {
	if h.InjectFn == nil {
		return nil
	}
	return h.InjectFn(ctx, target, action)
}

// Rollback implements Hook.
func (h HookFunc) Rollback(ctx context.Context, target Target, action Action, idempotencyKey string) error {
	if h.RollbackFn == nil {
		return nil
	}
	return h.RollbackFn(ctx, target, action, idempotencyKey)
}

// IdempotencyKey returns the stable recovery key for one applied injection.
// The same key is reused for every rollback retry of that injection.
func IdempotencyKey(runID string, seq int, targetID string, action ActionType) string {
	return fmt.Sprintf("%s/inj-%04d/%s/%s", runID, seq, targetID, action)
}
