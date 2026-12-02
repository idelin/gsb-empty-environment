package sim

import (
	"fmt"

	"prescreen.local/ps-187ff48e74/statefulset"
)

// TickRecord captures one control-loop iteration: the world observed before
// Reconcile, the actions issued, and the world after applying them.
type TickRecord struct {
	Tick       int64
	BeforePods []statefulset.PodView
	BeforePVCs []statefulset.PVCView
	Actions    []statefulset.ActionRecord
	AfterPods  []statefulset.PodView
	AfterPVCs  []statefulset.PVCView
}

// Check is one named verification assertion inside a scenario.
type Check struct {
	Name   string
	OK     bool
	Detail string
}

// Report is the result of one simulation scenario.
type Report struct {
	Name   string
	Checks []Check
	Ticks  []TickRecord
	OK     bool
}

// Driver pairs a Reconciler with its simulated Cluster and records the full
// deterministic timeline.
type Driver struct {
	R     *statefulset.Reconciler
	C     *Cluster
	Ticks []TickRecord
}

// NewDriver builds a Cluster and a Reconciler for spec.
func NewDriver(spec statefulset.Spec) (*Driver, error) {
	cluster := NewCluster()
	reconciler, err := statefulset.NewReconciler(spec, cluster)
	if err != nil {
		return nil, err
	}
	return &Driver{R: reconciler, C: cluster}, nil
}

// MustNewDriver panics if the spec is invalid; scenario specs are constants.
func MustNewDriver(spec statefulset.Spec) *Driver {
	driver, err := NewDriver(spec)
	if err != nil {
		panic(fmt.Sprintf("invalid scenario spec: %v", err))
	}
	return driver
}

// Step advances the world one tick and runs one Reconcile pass, recording the
// timeline. It panics if the reconciler returns an error.
func (d *Driver) Step() TickRecord {
	d.C.Advance()
	before := d.C.Snapshot()
	report, err := d.R.Reconcile()
	if err != nil {
		panic(fmt.Sprintf("reconcile error at tick %d: %v", len(d.Ticks)+1, err))
	}
	after := d.C.Snapshot()
	record := TickRecord{
		Tick:       report.Tick,
		BeforePods: append([]statefulset.PodView(nil), before.Pods...),
		BeforePVCs: append([]statefulset.PVCView(nil), before.PVCs...),
		Actions:    append([]statefulset.ActionRecord(nil), report.Actions...),
		AfterPods:  append([]statefulset.PodView(nil), after.Pods...),
		AfterPVCs:  append([]statefulset.PVCView(nil), after.PVCs...),
	}
	d.Ticks = append(d.Ticks, record)
	return record
}

// Run executes n control-loop steps.
func (d *Driver) Run(n int) {
	for i := 0; i < n; i++ {
		d.Step()
	}
}

// WaitUntil steps until predicate holds or maxSteps exhausted.
func (d *Driver) WaitUntil(predicate func() bool, maxSteps int) bool {
	for i := 0; i < maxSteps; i++ {
		d.Step()
		if predicate() {
			return true
		}
	}
	return predicate()
}

// WaitReady steps until exactly replicas pods exist and every one is Ready
// and not terminating.
func (d *Driver) WaitReady(replicas, maxSteps int) bool {
	return d.WaitUntil(func() bool {
		pods := d.C.SnapshotPods()
		if len(pods) != replicas {
			return false
		}
		for _, pod := range pods {
			if pod.Deleting || !pod.Ready {
				return false
			}
		}
		return true
	}, maxSteps)
}

// WaitBoundary steps until the Partition revision boundary is satisfied and
// every replica is Ready: ordinals < partition run oldVersion (if non-empty)
// and ordinals >= partition run newVersion.
func (d *Driver) WaitBoundary(partition int, newVersion, oldVersion string, maxSteps int) bool {
	specReplicas := d.R.Spec().Replicas
	return d.WaitUntil(func() bool {
		pods := d.C.SnapshotPods()
		if len(pods) != specReplicas {
			return false
		}
		index := map[int]statefulset.PodView{}
		for _, pod := range pods {
			index[pod.Ordinal] = pod
		}
		for ordinal := 0; ordinal < specReplicas; ordinal++ {
			pod, ok := index[ordinal]
			if !ok || pod.Deleting || !pod.Ready {
				return false
			}
			if ordinal < partition {
				if oldVersion != "" && pod.Revision != oldVersion {
					return false
				}
			} else if pod.Revision != newVersion {
				return false
			}
		}
		return true
	}, maxSteps)
}

// WaitStuck steps until the reconciler flags the rollout stuck.
func (d *Driver) WaitStuck(maxSteps int) bool {
	return d.WaitUntil(func() bool { return d.R.Status().Stuck }, maxSteps)
}

// TraceSince returns trace records with Seq greater than the given cutoff
// (use len(R.Trace()) captured before a stage).
func (d *Driver) TraceSince(cutoff int) []statefulset.ActionRecord {
	trace := d.R.Trace()
	var out []statefulset.ActionRecord
	for _, action := range trace {
		if action.Seq > cutoff {
			out = append(out, action)
		}
	}
	return out
}

// Cutoff returns the current trace length, suitable as a stage cutoff.
func (d *Driver) Cutoff() int { return len(d.R.Trace()) }

// ToTimeline converts recorded ticks into the core invariant-checker format.
func (d *Driver) ToTimeline() []statefulset.TimelineTick {
	out := make([]statefulset.TimelineTick, 0, len(d.Ticks))
	for _, tick := range d.Ticks {
		out = append(out, statefulset.TimelineTick{
			Tick:    tick.Tick,
			Pods:    tick.BeforePods,
			Actions: tick.Actions,
		})
	}
	return out
}

// MaxUnavailablePeak measures the largest number of unavailable replicas
// (missing, terminating or not Ready) across the recorded ticks restricted
// to the given tick index range [start, len).
func (d *Driver) MaxUnavailablePeak(start int, replicas int) int {
	peak := 0
	for i := start; i < len(d.Ticks); i++ {
		tick := d.Ticks[i]
		index := map[int]statefulset.PodView{}
		for _, pod := range tick.AfterPods {
			index[pod.Ordinal] = pod
		}
		unavailable := 0
		for ordinal := 0; ordinal < replicas; ordinal++ {
			pod, ok := index[ordinal]
			if !ok || pod.Deleting || !pod.Ready {
				unavailable++
			}
		}
		if unavailable > peak {
			peak = unavailable
		}
	}
	return peak
}

// ScenarioChecker accumulates named checks for one scenario report.
type ScenarioChecker struct {
	name   string
	checks []Check
}

// NewChecker starts a scenario checker.
func NewChecker(name string) *ScenarioChecker {
	return &ScenarioChecker{name: name}
}

// Check records a boolean assertion.
func (c *ScenarioChecker) Check(name string, ok bool, detail string) {
	if ok {
		detail = ""
	}
	c.checks = append(c.checks, Check{Name: name, OK: ok, Detail: detail})
}

// Checkf records a boolean assertion with a formatted failure detail.
func (c *ScenarioChecker) Checkf(name string, ok bool, format string, args ...any) {
	detail := ""
	if !ok {
		detail = fmt.Sprintf(format, args...)
	}
	c.Check(name, ok, detail)
}

// Fail records a fatal setup failure as a failed check.
func (c *ScenarioChecker) Fail(err error) *Report {
	c.Check("scenario setup", false, err.Error())
	return c.Done(nil)
}

// Done builds the report.
func (c *ScenarioChecker) Done(ticks []TickRecord) *Report {
	ok := true
	for _, check := range c.checks {
		if !check.OK {
			ok = false
			break
		}
	}
	return &Report{Name: c.name, Checks: c.checks, Ticks: ticks, OK: ok}
}

// IntsDetail renders an int slice for diagnostics.
func IntsDetail(values []int) string {
	return fmt.Sprintf("%v", values)
}
