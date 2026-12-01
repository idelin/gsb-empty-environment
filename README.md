# Stage/Task DAG Fault-Tolerance Scheduler

`prescreen.local/ps-e97cada712` is an importable, zero-dependency Go package for
the master node of a batch engine. It models a job as stages separated by
shuffle (wide) dependencies, tracks one committed output location per
partition, recovers from `FetchFailed`, fences stale retry generations and
speculatively duplicates long-tail tasks.

The package only makes scheduling decisions. It never contacts an executor:
callers consume `Action` values (`launch`, `kill`, `job_succeeded`,
`job_aborted`) and feed executor reports back into the scheduler.

## Quick start

```go
import (
    "time"

    scheduler "prescreen.local/ps-e97cada712"
)

job := scheduler.JobSpec{
    Name: "wordcount",
    Stages: []scheduler.StageSpec{
        {ID: 0, Name: "map", Partitions: 8},
        {ID: 1, Name: "reduce", Partitions: 4, Parents: []scheduler.StageID{0}},
    },
}

sched, err := scheduler.New(job, scheduler.DefaultOptions())
if err != nil {
    panic(err)
}

actions := sched.Start(time.Now())
for _, action := range actions {
    switch action.Kind {
    case scheduler.ActionLaunch:
        // Place action.Launch.Attempt on an executor, then report:
        // sched.ReportStarted(action.Launch.Attempt, "executor-1", now)
    case scheduler.ActionKill:
        // Stop action.Kill.Attempt on its executor.
    case scheduler.ActionJobSucceeded:
        // All partitions have exactly one committed output.
    case scheduler.ActionJobAborted:
        // action.Reason explains the stage failure budget violation.
    }
}
```

Executor reports:

```go
sched.ReportStarted(attempt, "executor-1", now)
sched.ReportProgress(attempt, 0.35, now)
sched.Tick(now) // evaluates speculation and launches ready tasks
sched.ReportSuccess(attempt, scheduler.OutputLocation{
    Executor: "executor-1",
    Address:  "shuffle://executor-1/attempt",
    Size:     1 << 20,
}, now)
sched.ReportFailure(attempt, "worker crashed", now)
sched.ReportFetchFailed(scheduler.FetchFailed{
    Reducer:           reducerAttempt,
    MapStage:          0,
    MissingPartitions: []scheduler.PartitionID{3, 7},
    Cause:             "disk corruption",
}, now)
sched.ReportExecutorLost("executor-1", now)
```

## Semantics

### Output table and exactly-once commit

`MapOutputTracker` stores at most one valid `MapOutput` per
`(StageID, PartitionID)`. `Commit` is first-writer-wins. Invalidation removes
the entry; a later recomputation may commit a replacement.

`ReportSuccess` serializes all completions. The first valid completion of a
task commits its location, marks the task committed and emits `Kill` directives
for every other in-flight attempt of that task. Concurrent original/speculative
completions therefore produce exactly one commit; the loser receives
`ErrTaskAlreadyCommitted`.

### FetchFailed and minimal recomputation

`ReportFetchFailed` takes the precise missing map partition set. Only those
partitions are invalidated and relaunched; committed outputs on other partitions
remain valid even though the stage epoch advances. If the report omits
partitions but names an executor, the scheduler derives the affected partitions
from `OutputsOnExecutor`.

Every recomputation increments the upstream stage's `AttemptEpoch`. Every
attempt remembers its creation epoch:

- a success, failure, progress or `FetchFailed` report from an older epoch is
  rejected with `ErrStaleAttempt` and cannot change the output table;
- each `FetchFailed` recovery counts as one stage failure;
- when `stage.failures > maxStageFailures`, the job transitions to
  `JobAborted`, all live attempts are killed and no further work is launched.

Per-stage `StageSpec.MaxFailures` overrides the global option. Task-level
failures are bounded separately by `Options.MaxTaskFailures`; exceeding that
budget retries the whole stage and consumes one stage failure.

### Speculative execution

`Tick` evaluates running, non-speculative attempts. It uses the configured
progress percentile (median by default) and estimates remaining time from the
observed progress rate:

```
remaining = elapsed * (1 - progress) / progress
```

An attempt is duplicated when its progress is below the percentile threshold
and its estimated total runtime (`elapsed + remaining`) is at least
`SlowFactor` times the median total runtime of its peers. Using total runtime
instead of raw remaining time avoids penalizing tasks that simply started later.
`MinProgress`, `MaxProgress`, `MinRunningTasks`, `Cooldown` and
`MaxSpeculativeAttemptsPerTask` bound when and how often speculation happens.

### Executor loss

`ReportExecutorLost` invalidates every committed output on the lost executor
and recomputes only the producing partition subset for each affected stage. It
also fails running attempts on that executor and retries their tasks.

## Read-only introspection

`Attempt`, `TaskStatus`, `StageStatus`, `Epoch`, `State`, `Stats` and
`Tracker` return snapshots safe for concurrent use. `TaskStatus.Attempts`
retains the attempt history for deterministic assertions.

## Tests

The test suite uses a virtual clock and fixed fault injection:

```bash
go test ./...
go test -race ./...
go vet ./...
```

Scenarios covered include:

- `FetchFailed` with a subset of map partitions, verifying only that subset is
  relaunched and unaffected outputs keep their original attempts;
- stale-epoch success rejection after recomputation;
- repeated stage failures crossing `maxStageFailures` and aborting the job;
- speculative original-wins and speculative-wins ordering, plus a concurrent
  completion race asserting one commit and one kill;
- executor loss invalidating only outputs hosted on the lost executor;
- an end-to-end deterministic simulation combining a long-tail map task with an
  injected shuffle corruption, stale late report and final job success.
