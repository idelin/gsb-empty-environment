package sched

import (
	"context"

	"prescreen.local/ps-59d261043b/cron"
)

// Handler executes one claimed trigger slot. Implementations must respect
// ctx cancellation promptly (especially for ConcurrencyReplace).
type Handler interface {
	Handle(ctx context.Context, job *Job, slot cron.Slot) error
}

// HandlerFunc adapts a function to the Handler interface.
type HandlerFunc func(ctx context.Context, job *Job, slot cron.Slot) error

// Handle implements Handler.
func (f HandlerFunc) Handle(ctx context.Context, job *Job, slot cron.Slot) error {
	return f(ctx, job, slot)
}
