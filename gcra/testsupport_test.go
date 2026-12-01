package gcra_test

import (
	"context"
	"fmt"
	"sync"

	"prescreen.local/ps-ea634371eb/gcra"
)

type faultFetcher struct {
	mu             sync.Mutex
	inner          gcra.LeaseFetcher
	down           bool
	fetchAttempts  int
	returnAttempts int
}

func newFaultFetcher(inner gcra.LeaseFetcher) *faultFetcher {
	return &faultFetcher{inner: inner}
}

func (f *faultFetcher) SetDown(down bool) {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.down = down
}

func (f *faultFetcher) IsDown() bool {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.down
}

func (f *faultFetcher) Attempts() (fetches, returns int) {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.fetchAttempts, f.returnAttempts
}

func (f *faultFetcher) FetchLease(ctx context.Context, request gcra.FetchRequest) (gcra.Lease, error) {
	f.mu.Lock()
	down := f.down
	f.fetchAttempts++
	f.mu.Unlock()
	if down {
		return gcra.Lease{}, fmt.Errorf("%w: injected network outage", gcra.ErrCoordinatorUnavailable)
	}
	return f.inner.FetchLease(ctx, request)
}

func (f *faultFetcher) ReturnLease(ctx context.Context, request gcra.ReturnRequest) (gcra.ReturnReceipt, error) {
	f.mu.Lock()
	down := f.down
	f.returnAttempts++
	f.mu.Unlock()
	if down {
		return gcra.ReturnReceipt{}, fmt.Errorf("%w: injected network outage", gcra.ErrCoordinatorUnavailable)
	}
	return f.inner.ReturnLease(ctx, request)
}
