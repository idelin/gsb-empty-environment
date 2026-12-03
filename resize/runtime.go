package resize

import (
	"context"
	"fmt"
	"sync"
)

// Runtime is the node-local cgroup/container runtime adapter. A production
// Kubelet integration implements these calls against the cgroup managers and
// the container runtime; tests and simulators use FakeRuntime.
type Runtime interface {
	// ApplyResources hot-updates CPU/memory cgroup settings for a running
	// container without restarting it (ResizePolicy=NotRequired).
	ApplyResources(ctx context.Context, containerID string, desired ResourceRequirements) error

	// RestartContainer performs a controlled restart of one container and applies
	// the desired resources when the new cgroup is created
	// (ResizePolicy=RestartContainer).
	RestartContainer(ctx context.Context, containerID string, desired ResourceRequirements) error

	// MemoryUsage returns the current memory usage in bytes used for the
	// memory-shrink safety precheck (a real adapter should read the cgroup
	// memory current/working-set value).
	MemoryUsage(ctx context.Context, containerID string) (int64, error)
}

// RestartOp is one container in a coordinated restart batch.
type RestartOp struct {
	ContainerID string
	Container   string
	Desired     ResourceRequirements
}

// BatchRestarter is an optional Runtime capability. When implemented, the
// coordinator submits all RestartContainer steps of one pod as a single
// coordinated batch (a restart barrier), instead of restarting containers one
// by one.
type BatchRestarter interface {
	RestartContainers(ctx context.Context, ops []RestartOp) error
}

// RuntimeCall records one runtime invocation for assertions.
type RuntimeCall struct {
	Operation   string
	ContainerID string
	Container   string
	Desired     ResourceRequirements
}

// FakeRuntime is an in-memory Runtime plus optional batch restarter. It is
// goroutine-safe and supports fault injection and per-container memory usage.
type FakeRuntime struct {
	mu sync.Mutex

	// applied stores the last successfully applied requirements keyed by
	// container runtime ID.
	applied map[string]ResourceRequirements
	// usage stores currentMemoryUsage keyed by container runtime ID.
	usage map[string]int64
	// restarts counts controlled restarts per container runtime ID.
	restarts map[string]int
	// calls is the ordered invocation log.
	calls []RuntimeCall

	// ApplyErr, when non-nil, is returned by every ApplyResources call.
	ApplyErr error
	// ApplyHook, when set, is invoked before mutation; returning an error fails
	// the apply and leaves the stored spec untouched.
	ApplyHook func(call RuntimeCall) error

	// RestartErr, when non-nil, is returned by every RestartContainer call.
	RestartErr error
	// RestartHook, when set, is invoked per RestartContainer call.
	RestartHook func(call RuntimeCall) error

	// BatchErr, when non-nil, makes RestartContainers fail without mutating.
	BatchErr error
	// BatchHook, when set, can inspect/inject failure for the whole batch.
	BatchHook func(ops []RestartOp) error

	// UsageErr, when non-nil, is returned by MemoryUsage.
	UsageErr error
}

// NewFakeRuntime creates an empty fake runtime.
func NewFakeRuntime() *FakeRuntime {
	return &FakeRuntime{
		applied:  make(map[string]ResourceRequirements),
		usage:    make(map[string]int64),
		restarts: make(map[string]int),
	}
}

// SetMemoryUsage configures currentMemoryUsage for a container.
func (f *FakeRuntime) SetMemoryUsage(containerID string, bytes int64) {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.usage[containerID] = bytes
}

// SetUsageErr configures a MemoryUsage failure.
func (f *FakeRuntime) SetUsageErr(err error) {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.UsageErr = err
}

// CurrentResources returns the last successfully applied spec for a container.
func (f *FakeRuntime) CurrentResources(containerID string) (ResourceRequirements, bool) {
	f.mu.Lock()
	defer f.mu.Unlock()
	r, ok := f.applied[containerID]
	return r, ok
}

// RestartCount returns how many controlled restarts a container underwent.
func (f *FakeRuntime) RestartCount(containerID string) int {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.restarts[containerID]
}

// Calls returns a copy of the invocation log.
func (f *FakeRuntime) Calls() []RuntimeCall {
	f.mu.Lock()
	defer f.mu.Unlock()
	out := make([]RuntimeCall, len(f.calls))
	copy(out, f.calls)
	return out
}

// CallsFor returns calls matching the operation and/or container name/id.
func (f *FakeRuntime) CallsFor(operation, containerID string) []RuntimeCall {
	f.mu.Lock()
	defer f.mu.Unlock()
	var out []RuntimeCall
	for _, c := range f.calls {
		if operation != "" && c.Operation != operation {
			continue
		}
		if containerID != "" && c.ContainerID != containerID {
			continue
		}
		out = append(out, c)
	}
	return out
}

// ApplyResources implements Runtime.
func (f *FakeRuntime) ApplyResources(ctx context.Context, containerID string, desired ResourceRequirements) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	f.mu.Lock()
	defer f.mu.Unlock()
	call := RuntimeCall{Operation: "ApplyResources", ContainerID: containerID, Desired: desired}
	f.calls = append(f.calls, call)
	if f.ApplyErr != nil {
		return f.ApplyErr
	}
	if f.ApplyHook != nil {
		if err := f.ApplyHook(call); err != nil {
			return err
		}
	}
	f.applied[containerID] = desired
	return nil
}

// RestartContainer implements Runtime.
func (f *FakeRuntime) RestartContainer(ctx context.Context, containerID string, desired ResourceRequirements) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	f.mu.Lock()
	defer f.mu.Unlock()
	call := RuntimeCall{Operation: "RestartContainer", ContainerID: containerID, Desired: desired}
	f.calls = append(f.calls, call)
	if f.RestartErr != nil {
		return f.RestartErr
	}
	if f.RestartHook != nil {
		if err := f.RestartHook(call); err != nil {
			return err
		}
	}
	f.restarts[containerID]++
	f.applied[containerID] = desired
	return nil
}

// RestartContainers implements BatchRestarter with atomic batch semantics: the
// batch is recorded and hooks/faults run before any spec is stored.
func (f *FakeRuntime) RestartContainers(ctx context.Context, ops []RestartOp) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	f.mu.Lock()
	defer f.mu.Unlock()
	for _, op := range ops {
		f.calls = append(f.calls, RuntimeCall{
			Operation: "RestartContainers", ContainerID: op.ContainerID,
			Container: op.Container, Desired: op.Desired,
		})
	}
	if f.BatchErr != nil {
		return f.BatchErr
	}
	if f.BatchHook != nil {
		if err := f.BatchHook(ops); err != nil {
			return err
		}
	}
	for _, op := range ops {
		f.restarts[op.ContainerID]++
		f.applied[op.ContainerID] = op.Desired
	}
	return nil
}

// MemoryUsage implements Runtime.
func (f *FakeRuntime) MemoryUsage(ctx context.Context, containerID string) (int64, error) {
	if err := ctx.Err(); err != nil {
		return 0, err
	}
	f.mu.Lock()
	defer f.mu.Unlock()
	if f.UsageErr != nil {
		return 0, f.UsageErr
	}
	return f.usage[containerID], nil
}

// FailingRuntime is a tiny Runtime whose ApplyResources always fails; useful
// for rollback tests without configuring FakeRuntime hooks.
type FailingRuntime struct {
	Err error
}

// ApplyResources always returns the configured error.
func (r *FailingRuntime) ApplyResources(context.Context, string, ResourceRequirements) error {
	if r.Err != nil {
		return r.Err
	}
	return fmt.Errorf("injected apply failure")
}

// RestartContainer always succeeds (not used in the hot-apply failure path).
func (r *FailingRuntime) RestartContainer(context.Context, string, ResourceRequirements) error {
	return nil
}

// MemoryUsage returns zero.
func (r *FailingRuntime) MemoryUsage(context.Context, string) (int64, error) { return 0, nil }
