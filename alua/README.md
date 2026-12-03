# alua — Go ALUA multipath state machine & ordered I/O retry queue

Importable, standard-library-only Go package implementing the host block
device multipath layer for dual-controller enterprise arrays over redundant
FC / iSCSI links.

```go
import "prescreen.local/ps-706b897d05/alua"
```

## What it does

- Models the four ALUA port-group states advertised by the array:
  `Active/Optimized` (`0x00`), `Active/Non-Optimized` (`0x10`),
  `Standby` (`0x20`), `Unavailable` (`0x30`) and `Transitioning` (`0x40`).
- Routes by the strict priority hierarchy
  `Optimized > Non-Optimized > queue/STPG`:
  Non-Optimized is used only when every Optimized path is unusable; normal
  business I/O is never dispatched to a Standby path; `Transitioning` /
  `Unavailable` (UA / ALUA state change) is queued for a short convergence
  grace instead of being declared a permanent failure.
- Classifies transport failures and SCSI Check Conditions
  (`SenseKey=0x06, ASC=0x2A, ASCQ=0x06` = ALUA state changed) and coalesces
  them into a single explicit `STPG` switch cycle with bounded retries and
  state-convergence polling.
- Replays unacknowledged in-flight requests after the switch. Every request
  keeps its submission sequence number; overlapping LBA ranges form an
  ordering chain, so overlapping writes are replayed/dispatched in strict
  submission order across a path switch (no out-of-order overwrite).
  Non-overlapping I/O still runs concurrently.
- Suppresses probe flapping with consecutive-failure/recovery hysteresis, a
  sliding flap window and a quarantine cooldown.
- Bounds queue waits with `Config.QueueTimeout` (`ErrQueueTimeout`) and
  per-request attempts with `Config.MaxAttempts` (`ErrRetryExhausted`).

## Transport boundary

The package never touches SCSI/iSCSI directly. Adapt a real transport to
`alua.Backend`:

```go
type Backend interface {
    Dispatch(ctx context.Context, pathID string, req *Request) (*Result, error)
    Probe(ctx context.Context, pathID string) error
    STPG(ctx context.Context, pgID int, want State) error
    States(ctx context.Context) (map[int]State, error)
}
```

Return `alua.NewTransportError(...)` for retryable link failures and
`alua.NewALUAStateChangedSense(pathID)` (or `*alua.SenseError`) for Check
Conditions; `alua.Classify` drives the state machine.

## Quick start

```go
m := alua.New(alua.Config{
    QueueTimeout:    2 * time.Second,
    TransitionGrace: 250 * time.Millisecond,
    SwitchTimeout:   5 * time.Second,
    Damp: alua.DampConfig{
        FailThreshold:    3,
        RecoverThreshold: 1,
        FlapWindow:       30 * time.Second,
        FlapLimit:        3,
        Quarantine:       10 * time.Second,
    },
}, myTransport)

_ = m.AddPath(alua.PathConfig{ID: "fc-a", PGID: 0, State: alua.StateOptimized, Preferred: true})
_ = m.AddPath(alua.PathConfig{ID: "iscsi-b", PGID: 1, State: alua.StateStandby})

res, err := m.Submit(ctx, &alua.Request{
    Op: alua.OpWrite, LBA: 1024, Length: 1, Data: payload,
})
```

Async ALUA notifications / probe results feed the machine via
`m.UpdateALUAStates(map[int]alua.State{...})` and
`m.ReportProbeResult(pathID, err)`; `m.RunProbeLoop(ctx, interval)` runs
periodic probes through `Backend.Probe`. `m.Failback(ctx)` actively issues
STPG to the preferred controller; routing also failbacks automatically when
the preferred group reports `Active/Optimized`.

Observability: `m.Stats()` returns counters/depths and `m.Events()` returns
a buffered event channel.

## Reliability tests

`go test ./alua/ -race` runs the deterministic suite (fake dual-controller
array in `fake_test.go`):

- `TestOverlappingWritesOrderedDuringFailover` — same-LBA overlapping writes
  across a transport reset and an ALUA State Changed Check Condition:
  explicit STPG to the standby peer, W1 replay strictly before W2, final
  value is the last write, no I/O to Standby before STPG.
- `TestThreeOverlappingWritesStrictOrder` — three overlapping writes with a
  fast first failure; manager ack order and dispatch/replay order are
  `1 → 2 → 3`.
- `TestPathFlapDampingSuppressesOscillation` — manual clock scripted flaps:
  isolated blips stay routed, hysteresis toggles, three flaps open
  quarantine, zero STPG cycles from probe noise.
- `TestAllPathsDownQueueTimeout` — all paths down: requests queue,
  `ErrQueueTimeout` after `QueueTimeout`, zero backend dispatches, manager
  serves again after recovery.
- `TestTransitioningStateQueuesBriefly` and
  `TestTransitionGraceBeforeNonOptimizedFallback` — Transitioning queues
  and converges; grace window before Non-Optimized demotion.
- `TestStandbyOnlyTriggersSTPGPromotion` — Standby-only topology triggers
  STPG promotion before any dispatch.
- `TestRoutingPriorityHierarchy`, `TestFailbackToPreferredPath`,
  `TestProbePathAndLoopDamping`, `TestFatalErrorTerminatesImmediately`,
  `TestRetryExhaustionAndCoalescedSwitchBounds`, `TestRemovePathUpdatesSelection`,
  `TestCallerContextCancelUnblocksQueue`, `TestClassifyErrors`,
  `TestReadDispatchReturnsData`.
