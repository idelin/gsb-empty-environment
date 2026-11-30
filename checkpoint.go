package workflow

import (
	"encoding/json"
	"errors"
	"fmt"
)

const snapshotVersion = 1

// Snapshot is a serializable point-in-time checkpoint. It contains no live
// goroutines or contexts. A Running node or fan-out item is normalized to
// Pending when restored, so interrupted work is retried from its last known
// durable boundary.
type Snapshot struct {
	Version      int                     `json:"version"`
	WorkflowName string                  `json:"workflowName,omitempty"`
	Nodes        map[string]NodeSnapshot `json:"nodes"`
	Aborted      bool                    `json:"aborted,omitempty"`
	Terminal     bool                    `json:"terminal,omitempty"`
	Failed       []string                `json:"failed,omitempty"`
}

// NodeSnapshot is the checkpoint representation of one node.
type NodeSnapshot struct {
	State            NodeState       `json:"state"`
	Output           interface{}     `json:"output,omitempty"`
	Error            string          `json:"error,omitempty"`
	Attempts         int             `json:"attempts,omitempty"`
	ToleratedFailure bool            `json:"toleratedFailure,omitempty"`
	FanOut           *FanOutSnapshot `json:"fanOut,omitempty"`
}

// FanOutSnapshot preserves the expanded item list and per-item progress.
type FanOutSnapshot struct {
	Expanded bool                 `json:"expanded"`
	Items    []FanOutItemSnapshot `json:"items,omitempty"`
}

// FanOutItemSnapshot is the checkpoint representation of one child instance.
type FanOutItemSnapshot struct {
	Index            int         `json:"index"`
	Item             interface{} `json:"item,omitempty"`
	State            NodeState   `json:"state"`
	Output           interface{} `json:"output,omitempty"`
	Error            string      `json:"error,omitempty"`
	Attempts         int         `json:"attempts,omitempty"`
	ToleratedFailure bool        `json:"toleratedFailure,omitempty"`
}

// Snapshot returns a consistent copy of the current execution state. It is
// safe to call while Run is active.
func (e *Engine) Snapshot() Snapshot {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.snapshotLocked()
}

func (e *Engine) snapshotLocked() Snapshot {
	snapshot := Snapshot{
		Version:      snapshotVersion,
		WorkflowName: e.workflow.Name,
		Nodes:        make(map[string]NodeSnapshot, len(e.nodes)),
		Aborted:      e.aborted,
		Terminal:     e.terminal,
	}
	for _, name := range e.order {
		runtime := e.nodes[name]
		if runtime == nil {
			continue
		}
		nodeSnapshot := NodeSnapshot{
			State:            runtime.state,
			Output:           runtime.output,
			Attempts:         runtime.attempts,
			ToleratedFailure: runtime.tolerated,
		}
		if runtime.err != nil {
			nodeSnapshot.Error = runtime.err.Error()
		}
		if runtime.fanOut != nil {
			fanOut := &FanOutSnapshot{Expanded: runtime.fanOut.expanded}
			fanOut.Items = make([]FanOutItemSnapshot, len(runtime.fanOut.items))
			for i, item := range runtime.fanOut.items {
				itemSnapshot := FanOutItemSnapshot{
					Index:            item.index,
					Item:             item.value,
					State:            item.state,
					Output:           item.output,
					Attempts:         item.attempts,
					ToleratedFailure: item.tolerated,
				}
				if item.err != nil {
					itemSnapshot.Error = item.err.Error()
				}
				fanOut.Items[i] = itemSnapshot
			}
			nodeSnapshot.FanOut = fanOut
		}
		if runtime.state == StateFailed {
			snapshot.Failed = append(snapshot.Failed, name)
		}
		snapshot.Nodes[name] = nodeSnapshot
	}
	return snapshot
}

// MarshalSnapshot returns the checkpoint encoded as JSON.
func (e *Engine) MarshalSnapshot() ([]byte, error) {
	return json.Marshal(e.Snapshot())
}

// UnmarshalSnapshot decodes a JSON checkpoint without restoring it.
func UnmarshalSnapshot(data []byte) (Snapshot, error) {
	var snapshot Snapshot
	if err := json.Unmarshal(data, &snapshot); err != nil {
		return Snapshot{}, err
	}
	return snapshot, validateSnapshotVersion(snapshot)
}

func validateSnapshotVersion(snapshot Snapshot) error {
	if snapshot.Version != 0 && snapshot.Version != snapshotVersion {
		return fmt.Errorf("unsupported checkpoint version %d", snapshot.Version)
	}
	return nil
}

// Resume constructs an engine and restores the supplied checkpoint. The
// workflow is validated again, but already Succeeded/Skipped nodes are not
// re-executed.
func Resume(w *Workflow, executor interface{}, snapshot Snapshot, opts ...Option) (*Engine, error) {
	engine, err := New(w, executor, opts...)
	if err != nil {
		return nil, err
	}
	if err := engine.Resume(snapshot); err != nil {
		return nil, err
	}
	return engine, nil
}

// ResumeBytes decodes a JSON checkpoint and constructs a restored engine.
func ResumeBytes(w *Workflow, executor interface{}, data []byte, opts ...Option) (*Engine, error) {
	snapshot, err := UnmarshalSnapshot(data)
	if err != nil {
		return nil, err
	}
	return Resume(w, executor, snapshot, opts...)
}

// Resume restores this engine from a checkpoint. The engine must not be
// running. Calling Resume on an engine that has already reached a terminal
// state replaces that execution state with the checkpoint.
func (e *Engine) Resume(snapshot Snapshot) error {
	if err := validateSnapshotVersion(snapshot); err != nil {
		return err
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.running {
		return errors.New("cannot resume while the engine is running")
	}
	if snapshot.WorkflowName != "" && e.workflow.Name != "" && snapshot.WorkflowName != e.workflow.Name {
		return fmt.Errorf("checkpoint belongs to workflow %q, not %q", snapshot.WorkflowName, e.workflow.Name)
	}
	for name := range snapshot.Nodes {
		if _, exists := e.nodes[name]; !exists {
			return fmt.Errorf("checkpoint contains unknown node %q", name)
		}
	}

	for _, job := range e.jobs {
		job.cancel()
	}
	e.jobs = make(map[uint64]*activeJob)
	e.queue = nil
	e.active = 0
	e.aborted = snapshot.Aborted
	e.terminal = false
	e.finalErr = nil

	for _, name := range e.order {
		runtime := e.nodes[name]
		saved, exists := snapshot.Nodes[name]
		if !exists {
			// Newly added nodes are allowed to start from Pending.
			runtime.state = StatePending
			runtime.output = nil
			runtime.err = nil
			runtime.attempts = 0
			runtime.tolerated = false
			runtime.fanOut = nil
			continue
		}
		if saved.State != "" && !saved.State.Valid() {
			return fmt.Errorf("checkpoint node %q has invalid state %q", name, saved.State)
		}
		runtime.state = saved.State
		runtime.output = saved.Output
		runtime.err = savedError(saved.Error)
		runtime.attempts = saved.Attempts
		runtime.tolerated = saved.ToleratedFailure
		runtime.fanOut = restoreFanOut(saved.FanOut)
		if runtime.fanOut != nil {
			for _, item := range runtime.fanOut.items {
				if item.state == "" {
					item.state = StatePending
				}
				if !item.state.Valid() {
					return fmt.Errorf("checkpoint node %q has invalid fan-out state %q", name, item.state)
				}
			}
		}

		if runtime.state == "" {
			runtime.state = StatePending
		}
		switch runtime.state {
		case StateRunning:
			if runtime.fanOut != nil && runtime.fanOut.expanded {
				// Resume the remaining children of a partially completed
				// fan-out group.
				for _, item := range runtime.fanOut.items {
					if item.state == StateRunning || item.state == StatePending || item.state == "" {
						item.state = StatePending
					}
				}
			} else {
				runtime.state = StatePending
				runtime.output = nil
				runtime.fanOut = nil
			}
		case StatePending:
			if runtime.fanOut != nil && !runtime.fanOut.expanded {
				runtime.fanOut = nil
			}
		}
	}

	if snapshot.Terminal {
		// A terminal checkpoint may have been taken at the exact instant a
		// fail-fast cancellation was delivered. Ensure it remains terminal and
		// cannot contradict the recorded failed set.
		for _, name := range e.order {
			runtime := e.nodes[name]
			if runtime.state == StateRunning || runtime.state == StatePending {
				runtime.state = StateOmitted
			}
			if runtime.fanOut != nil {
				for _, item := range runtime.fanOut.items {
					if item.state == StateRunning || item.state == StatePending || item.state == "" {
						item.state = StateOmitted
					}
				}
			}
		}
		e.terminal = true
		failed := append([]string(nil), snapshot.Failed...)
		if len(failed) == 0 {
			for _, name := range e.order {
				if e.nodes[name].state == StateFailed {
					failed = append(failed, name)
				}
			}
		}
		if len(failed) > 0 {
			e.finalErr = &ExecutionError{Failed: failed, Aborted: e.aborted}
		}
		return nil
	}

	if e.allTerminalLocked() {
		e.finalizeLocked()
	}
	return nil
}

func restoreFanOut(saved *FanOutSnapshot) *fanOutRuntime {
	if saved == nil {
		return nil
	}
	fanOut := &fanOutRuntime{expanded: saved.Expanded}
	fanOut.items = make([]*fanOutItem, 0, len(saved.Items))
	for index, item := range saved.Items {
		fanOut.items = append(fanOut.items, &fanOutItem{
			index:     index,
			value:     item.Item,
			state:     item.State,
			output:    item.Output,
			err:       savedError(item.Error),
			attempts:  item.Attempts,
			tolerated: item.ToleratedFailure,
		})
	}
	return fanOut
}

func savedError(message string) error {
	if message == "" {
		return nil
	}
	return errors.New(message)
}
