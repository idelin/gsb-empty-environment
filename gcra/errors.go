package gcra

import (
	"errors"
	"fmt"
)

var (
	ErrInvalidConfig           = errors.New("gcra: invalid GCRA configuration")
	ErrInvalidQuantity         = errors.New("gcra: quantity must be greater than zero")
	ErrInvalidRequest          = errors.New("gcra: invalid lease request")
	ErrOverflow                = errors.New("gcra: integer nanosecond overflow")
	ErrReservationClosed       = errors.New("gcra: reservation is already closed")
	ErrLeaseNotFound           = errors.New("gcra: lease not found")
	ErrLeaseNotActive          = errors.New("gcra: lease is not active")
	ErrInvalidLeaseConsumption = errors.New("gcra: lease consumption exceeds granted tokens")
	ErrCoordinatorUnavailable  = errors.New("gcra: coordinator is unavailable")
	ErrRateLimited             = errors.New("gcra: rate limited")
)

// RateLimitError carries the exact nanosecond Retry-After decision from GCRA.
type RateLimitError struct {
	Key      string
	Decision Decision
}

func (e *RateLimitError) Error() string {
	if e.Decision.RetryAfter > 0 {
		return fmt.Sprintf("gcra: key %q is rate limited; retry after %s", e.Key, e.Decision.RetryAfter)
	}
	return fmt.Sprintf("gcra: key %q is rate limited", e.Key)
}

func (e *RateLimitError) Unwrap() error { return ErrRateLimited }
