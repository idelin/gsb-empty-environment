# scheduler

`scheduler` is a standard-library-only Go package for critical-path-first,
multidimensional resource scheduling of DAG workflows.

## Features

- Validates node IDs, edges and DAG acyclicity with Kahn topological sort.
- Runs forward/backward CPM and exposes earliest start, latest start, slack
  and one critical path.
- Schedules each round by ascending CPM slack, then applies CPU, memory and
  GPU quota packing.
- Guards the first blocked high-priority task with a future resource
  reservation so queued tasks cannot consume its earliest release slot.
- Supports `fail-fast` and `continue-on-unrelated` failure propagation.
- Marks the transitive unreachable closure as `SKIPPED`, releases allocations
  and records an acquisition/release ledger.
- Uses a deterministic virtual timeline, so tests do not sleep.

## Usage

```go
package main

import (
    "context"
    "fmt"
    "time"

    "prescreen.local/ps-1ff91d5e72/scheduler"
)

func main() {
    dag := scheduler.DAG{
        Nodes: []scheduler.Node{
            {ID: "extract", Duration: 2 * time.Second, Requirements: scheduler.Resources{CPU: 2, Memory: 4, GPU: 0}},
            {ID: "train", Duration: 10 * time.Second, Requirements: scheduler.Resources{CPU: 4, Memory: 16, GPU: 1}},
            {ID: "publish", Duration: time.Second, Requirements: scheduler.Resources{CPU: 1, Memory: 2, GPU: 0}},
        },
        Edges: []scheduler.Edge{
            {From: "extract", To: "train"},
            {From: "train", To: "publish"},
        },
    }

    report, err := scheduler.Schedule(context.Background(), dag, scheduler.Config{
        Capacity: scheduler.Resources{CPU: 8, Memory: 32, GPU: 2},
        Policy:   scheduler.PolicyContinueOnUnrelated,
        Failure: func(node scheduler.Node) error {
            if node.ID == "train" {
                return fmt.Errorf("training worker failed")
            }
            return nil
        },
    })
    if err != nil {
        panic(err)
    }

    fmt.Println(report.Status, report.Makespan, report.CriticalPath)
    for id, node := range report.Nodes {
        fmt.Printf("%s: %s [%s,%s] slack=%s\n", id, node.Status, node.Start, node.End, node.Slack)
    }
}
```

`Scheduler.New` followed by `Scheduler.Run` gives access to `UsedResources`
after the run. `Config.DispatchHook` receives every dispatch record and can
bridge the deterministic plan to a real executor.

## Tests

```sh
go test ./... -count=1
```

The suite covers CPM values and cycle rejection, a multidimensional bottleneck
timeline with optimal 13s makespan, large-task anti-starvation/reservation
with a 15s resource-work lower bound, reservation conflict deferral, both
failure policies with transitive `SKIPPED` propagation, a 300-node DAG and
zero resource leakage.
