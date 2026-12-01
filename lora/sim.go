package lora

import "fmt"

// Arrival is one scripted request injection at a virtual tick.
type Arrival struct {
	At      Tick
	Request *Request
}

// Script is a fully deterministic simulation workload: a set of timed
// arrivals and a horizon (inclusive).
type Script struct {
	Adapters []AdapterSpec
	Arrivals []Arrival
	Horizon  Tick
}

// Result contains the final scheduler, the ordered event trace, a snapshot
// per tick, accounting stats and any invariant violations observed.
type Result struct {
	Scheduler        *Scheduler
	Events           []Event
	Snapshots        []Snapshot
	Stats            Stats
	Requests         []*Request
	ValidationErrors []string
}

// Run executes a deterministic tick-by-tick simulation. At every tick it
// injects arrivals scheduled for that tick, drives one OnTick step
// (completions -> deadline expiry -> joint Plan), records a snapshot and,
// when Config.ValidateEachTick is set, checks invariants.
//
// The same Config and Script always produce byte-identical event traces and
// request outcomes: all decisions sort their inputs and no wall clock or
// random source is used.
func Run(cfg Config, script Script) (*Result, error) {
	sched, err := New(cfg)
	if err != nil {
		return nil, err
	}
	for _, spec := range script.Adapters {
		if err := sched.RegisterAdapter(spec); err != nil {
			return nil, err
		}
	}
	arrivals := make(map[Tick][]*Request)
	for _, a := range script.Arrivals {
		if a.Request == nil {
			return nil, fmt.Errorf("lora: script arrival at tick %d has nil request", a.At)
		}
		if a.Request.Arrival != a.At {
			return nil, fmt.Errorf("lora: script arrival tick %d but request %q arrival %d",
				a.At, a.Request.ID, a.Request.Arrival)
		}
		arrivals[a.At] = append(arrivals[a.At], a.Request)
	}

	snapshots := make([]Snapshot, 0, script.Horizon+1)
	var validationErrors []string
	for now := Tick(0); now <= script.Horizon; now++ {
		for _, req := range arrivals[now] {
			if err := sched.Submit(req); err != nil {
				return nil, err
			}
		}
		sched.OnTick(now)
		snapshots = append(snapshots, sched.Snapshot(now))
		if cfg.ValidateEachTick {
			if err := sched.ValidateInvariants(); err != nil {
				validationErrors = append(validationErrors, fmt.Sprintf("tick %d: %v", now, err))
			}
		}
	}

	return &Result{
		Scheduler:        sched,
		Events:           sched.Events(),
		Snapshots:        snapshots,
		Stats:            sched.Stats(),
		Requests:         sched.RequestList(),
		ValidationErrors: validationErrors,
	}, nil
}

// CountEvents returns the number of trace events of the given type.
func CountEvents(events []Event, typ EventType) int {
	n := 0
	for _, ev := range events {
		if ev.Type == typ {
			n++
		}
	}
	return n
}

// EventsOf returns all events of one type in trace order.
func EventsOf(events []Event, typ EventType) []Event {
	var out []Event
	for _, ev := range events {
		if ev.Type == typ {
			out = append(out, ev)
		}
	}
	return out
}
