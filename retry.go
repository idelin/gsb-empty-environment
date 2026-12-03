package snapshotcoord

import (
	"context"
	"time"
)

// RetryPolicy controls exponential backoff for CSI deletion attempts. A zero
// InitialInterval is normalized to one millisecond.
type RetryPolicy struct {
	InitialInterval time.Duration
	MaxInterval     time.Duration
	Multiplier      float64
}

// DefaultRetryPolicy returns conservative bounded exponential backoff.
func DefaultRetryPolicy() RetryPolicy {
	return RetryPolicy{
		InitialInterval: 10 * time.Millisecond,
		MaxInterval:     time.Second,
		Multiplier:      2,
	}
}

// Delay returns the wait before attempt+1. attempt starts at one for the first retry.
func (p RetryPolicy) Delay(attempt int) time.Duration {
	initial := p.InitialInterval
	if initial <= 0 {
		initial = time.Millisecond
	}
	maxInterval := p.MaxInterval
	if maxInterval <= 0 {
		maxInterval = 5 * time.Second
	}
	multiplier := p.Multiplier
	if multiplier <= 0 {
		multiplier = 2
	}

	delay := initial
	for current := 1; current < attempt; current++ {
		delay = time.Duration(float64(delay) * multiplier)
		if delay <= 0 || delay >= maxInterval {
			return maxInterval
		}
	}
	if delay > maxInterval {
		return maxInterval
	}
	return delay
}

// deleteCSISnapshotWithRetry calls CSI DeleteSnapshot until it succeeds or ctx is canceled.
// Transient driver errors are retried with the configured backoff; terminal object validation
// is handled by the caller before entering this loop.
func (c *Coordinator) deleteCSISnapshotWithRetry(ctx context.Context, handle string) error {
	if c.deleter == nil {
		return ErrCSIDriverUnavailable
	}

	attempt := 0
	for {
		if err := ctx.Err(); err != nil {
			return err
		}
		attempt++
		if err := c.deleter.DeleteSnapshot(ctx, handle); err == nil {
			return nil
		}

		delay := c.retry.Delay(attempt)
		timer := time.NewTimer(delay)
		select {
		case <-ctx.Done():
			if !timer.Stop() {
				select {
				case <-timer.C:
				default:
				}
			}
			return ctx.Err()
		case <-timer.C:
		}
	}
}
