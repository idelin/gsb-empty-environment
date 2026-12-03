package autoscaler

import (
	"errors"
	"fmt"
	"sort"
	"strings"
	"time"
)

// Scale-down node block reasons.
const (
	BlockNotUnneeded    = "node-is-needed"
	BlockUnneededTime   = "unneeded-time-not-elapsed"
	BlockCooldown       = "global-cooldown"
	BlockLocalStorage   = "pod-uses-local-storage"
	BlockOrphanPod      = "pod-has-no-controller"
	BlockMirrorPod      = "static-or-mirror-pod"
	BlockPDB            = "pod-disruption-budget"
	BlockReplayConflict = "reschedule-replay-conflict"
	BlockMaxNodes       = "maximum-nodes-to-remove"
	BlockUnknownNode    = "unknown-node"
	BlockPendingPods    = "pending-pods-present"
	BlockMinGroupSize   = "node-group-min-size"
)

// NodeBlock describes a node that cannot be removed.
type NodeBlock struct {
	Node   string
	Reason string
	Detail string
}

// ScaleDownOptions configures scale-down candidate selection and replay.
type ScaleDownOptions struct {
	Now time.Time

	CPUUtilizationThreshold    float64
	MemoryUtilizationThreshold float64

	UnneededTime               time.Duration
	ScaleDownDelayAfterAdd     time.Duration
	ScaleDownDelayAfterDelete  time.Duration
	ScaleDownDelayAfterFailure time.Duration

	State *CooldownState

	// Candidates restricts the candidate set to these node names. When empty,
	// nodes whose utilization is at or below the thresholds are considered.
	Candidates []string
	// MaxNodesToRemove caps the selected set. Zero means no cap.
	MaxNodesToRemove int
	// BlockOnPendingPods refuses scale-down while autoscaler-relevant pending
	// pods exist. The default from DefaultScaleDownOptions is true.
	BlockOnPendingPods bool
	// AssumeUnneededStable treats nodes below threshold as having already
	// satisfied UnneededTime when no State is supplied. It is intended for
	// one-shot simulations, not for production control loops.
	AssumeUnneededStable bool
}

// DefaultScaleDownOptions returns conservative production defaults.
func DefaultScaleDownOptions() ScaleDownOptions {
	return ScaleDownOptions{
		CPUUtilizationThreshold:    0.5,
		MemoryUtilizationThreshold: 0.5,
		UnneededTime:               10 * time.Minute,
		ScaleDownDelayAfterAdd:     10 * time.Minute,
		ScaleDownDelayAfterDelete:  10 * time.Minute,
		BlockOnPendingPods:         true,
	}
}

// ReplayResult describes a full re-placement simulation.
type ReplayResult struct {
	Feasible     bool
	RemovedNodes []string
	Placements   map[string]string
	Unplaced     []UnschedulablePod
	Evacuated    []string
	Reason       string
}

// ScaleDownPlan is the outcome of candidate selection plus replay.
type ScaleDownPlan struct {
	Feasible    bool
	Candidates  []string
	Blocked     []NodeBlock
	Replay      ReplayResult
	Reasons     []string
	CooldownEnd time.Time
}

func normalizeScaleDownOptions(opts ScaleDownOptions) ScaleDownOptions {
	if opts.CPUUtilizationThreshold < 0 {
		opts.CPUUtilizationThreshold = 0
	}
	if opts.MemoryUtilizationThreshold < 0 {
		opts.MemoryUtilizationThreshold = 0
	}
	if opts.ScaleDownDelayAfterAdd < 0 {
		opts.ScaleDownDelayAfterAdd = 0
	}
	return opts
}

func cooldownConfig(opts ScaleDownOptions) CooldownConfig {
	return CooldownConfig{
		ScaleDownDelayAfterAdd:     opts.ScaleDownDelayAfterAdd,
		ScaleDownUnneededTime:      opts.UnneededTime,
		ScaleDownDelayAfterDelete:  opts.ScaleDownDelayAfterDelete,
		ScaleDownDelayAfterFailure: opts.ScaleDownDelayAfterFailure,
	}
}

// PlanScaleDown chooses low-utilization nodes and verifies that all movable
// pods can be re-placed on surviving nodes without violating topology, pod
// affinity, or disruption budgets.
func PlanScaleDown(cluster Cluster, now time.Time, opts ScaleDownOptions) (ScaleDownPlan, error) {
	view := normalizeCluster(cluster)
	if now.IsZero() {
		now = opts.Now
	}
	if now.IsZero() {
		now = view.Now
	}
	opts = normalizeScaleDownOptions(opts)
	plan := ScaleDownPlan{Replay: ReplayResult{Placements: map[string]string{}}}
	if opts.BlockOnPendingPods && len(view.Pending) > 0 {
		plan.Reasons = append(plan.Reasons, "pending pods are present")
		plan.Blocked = append(plan.Blocked, NodeBlock{Reason: BlockPendingPods, Detail: fmt.Sprintf("%d pending pods", len(view.Pending))})
		return plan, nil
	}

	// Observe all nodes first so continuous-unneeded timers are current.
	unneeded := make(map[string]bool, len(view.Nodes))
	for _, node := range view.Nodes {
		unneeded[node.Name] = nodeIsUnneeded(node, opts)
	}
	// An explicitly supplied candidate set is authoritative: the caller has
	// already established that these nodes are idle candidates.
	for _, name := range opts.Candidates {
		if _, ok := unneeded[name]; ok {
			unneeded[name] = true
		}
	}
	if opts.State != nil {
		opts.State.ensureMaps()
		if !view.LastScaleUpAt.IsZero() && view.LastScaleUpAt.After(opts.State.LastScaleUp) {
			opts.State.LastScaleUp = view.LastScaleUpAt
		}
		if !view.LastScaleDownAt.IsZero() && view.LastScaleDownAt.After(opts.State.LastScaleDown) {
			opts.State.LastScaleDown = view.LastScaleDownAt
		}
		opts.State.ObserveNodes(now, unneeded)
	}

	if blocked, until, reason := checkGlobalCooldown(view, opts, now); blocked {
		plan.Reasons = append(plan.Reasons, reason)
		plan.CooldownEnd = until
		plan.Blocked = append(plan.Blocked, NodeBlock{Reason: BlockCooldown, Detail: reason})
		return plan, nil
	}

	if len(opts.Candidates) > 0 {
		known := map[string]bool{}
		for _, node := range view.Nodes {
			known[node.Name] = true
		}
		for _, name := range opts.Candidates {
			if !known[name] {
				plan.Blocked = append(plan.Blocked, NodeBlock{Node: name, Reason: BlockUnknownNode})
			}
		}
	}
	candidateNames := candidateNodeNames(view, unneeded, opts)
	if len(candidateNames) == 0 {
		plan.Reasons = append(plan.Reasons, "no node below utilization thresholds")
		return plan, nil
	}

	eligible := make([]string, 0, len(candidateNames))
	for _, name := range candidateNames {
		ok, _, reason := nodeEligibleForScaleDown(opts.State, name, now, opts)
		if !ok {
			if reason == "" {
				reason = BlockUnneededTime
			}
			plan.Blocked = append(plan.Blocked, NodeBlock{Node: name, Reason: reason})
			continue
		}
		eligible = append(eligible, name)
	}
	if len(eligible) == 0 {
		plan.Reasons = append(plan.Reasons, "no candidate has satisfied the unneeded-time window")
		return plan, nil
	}

	// Static workload blockers. DaemonSet pods are intentionally ignored:
	// they disappear with the node and are not counted as eviction risk.
	staticOK := make([]string, 0, len(eligible))
	for _, name := range eligible {
		if block, blocked := staticNodeBlock(view, name); blocked {
			plan.Blocked = append(plan.Blocked, block)
			continue
		}
		staticOK = append(staticOK, name)
	}
	if len(staticOK) == 0 {
		plan.Reasons = append(plan.Reasons, "all candidates are blocked by workload or storage constraints")
		return plan, nil
	}

	minOK, minBlocked := filterMinGroupSize(view, staticOK)
	plan.Blocked = append(plan.Blocked, minBlocked...)
	if len(minOK) == 0 {
		plan.Reasons = append(plan.Reasons, "all candidates would violate node-group minSize")
		return plan, nil
	}

	// PDB budget is evaluated for the candidate set as a whole.
	pdbOK, pdbBlocked := filterPDBFeasible(view, minOK)
	plan.Blocked = append(plan.Blocked, pdbBlocked...)
	if len(pdbOK) == 0 {
		plan.Reasons = append(plan.Reasons, "all candidates are blocked by pod disruption budgets")
		return plan, nil
	}
	if opts.MaxNodesToRemove > 0 && len(pdbOK) > opts.MaxNodesToRemove {
		for _, name := range pdbOK[opts.MaxNodesToRemove:] {
			plan.Blocked = append(plan.Blocked, NodeBlock{Node: name, Reason: BlockMaxNodes})
		}
		pdbOK = pdbOK[:opts.MaxNodesToRemove]
	}

	// First try the whole set. If it is infeasible, find the largest feasible
	// subset. The subset search is important: a pair of nodes can jointly be
	// unsafe even when each node individually looks removable.
	whole := replayCandidateSet(view, pdbOK, opts)
	if whole.Feasible {
		plan.Feasible = len(pdbOK) > 0
		plan.Candidates = append([]string(nil), pdbOK...)
		plan.Replay = whole
		return plan, nil
	}
	selected, selectedReplay := largestFeasibleSubset(view, pdbOK, opts)
	for _, name := range pdbOK {
		if containsString(selected, name) {
			continue
		}
		detail := ""
		if single := replayCandidateSet(view, []string{name}, opts); !single.Feasible {
			detail = replayConflictDetail(single)
		} else {
			detail = "conflicts with another candidate in the joint replay"
		}
		plan.Blocked = append(plan.Blocked, NodeBlock{
			Node:   name,
			Reason: BlockReplayConflict,
			Detail: detail,
		})
	}
	plan.Replay = selectedReplay
	plan.Candidates = selected
	plan.Feasible = len(selected) > 0 && selectedReplay.Feasible
	if !plan.Feasible {
		plan.Reasons = append(plan.Reasons, "no candidate node can be removed without losing schedulability")
	}
	return plan, nil
}

func containsString(values []string, want string) bool {
	for _, value := range values {
		if value == want {
			return true
		}
	}
	return false
}

func largestFeasibleSubset(view clusterView, candidates []string, opts ScaleDownOptions) ([]string, ReplayResult) {
	if len(candidates) == 0 {
		return nil, ReplayResult{Feasible: true, Placements: map[string]string{}}
	}
	if len(candidates) <= 12 {
		for size := len(candidates) - 1; size >= 1; size-- {
			var best []string
			var bestResult ReplayResult
			found := false
			enumerateCombinations(len(candidates), size, func(indices []int) bool {
				trial := make([]string, len(indices))
				for i, index := range indices {
					trial[i] = candidates[index]
				}
				result := replayCandidateSet(view, trial, opts)
				if result.Feasible {
					best = trial
					bestResult = result
					found = true
					return true
				}
				return false
			})
			if found {
				return best, bestResult
			}
		}
		return nil, ReplayResult{Feasible: false, Placements: map[string]string{}, Reason: "no feasible candidate subset"}
	}

	// For larger sets, try a single seed, then pair seeds, and greedily add
	// nodes. This remains polynomial while still discovering pair-only
	// feasible combinations.
	var best []string
	var bestResult ReplayResult
	trySeed := func(seed []string) {
		result := replayCandidateSet(view, seed, opts)
		if !result.Feasible {
			return
		}
		trial := append([]string(nil), seed...)
		for _, name := range candidates {
			if containsString(trial, name) {
				continue
			}
			next := append(append([]string(nil), trial...), name)
			if r := replayCandidateSet(view, next, opts); r.Feasible {
				trial = next
				result = r
			}
		}
		if len(trial) > len(best) {
			best = trial
			bestResult = result
		}
	}
	for i := range candidates {
		trySeed([]string{candidates[i]})
	}
	for i := 0; i < len(candidates); i++ {
		for j := i + 1; j < len(candidates); j++ {
			trySeed([]string{candidates[i], candidates[j]})
		}
	}
	if best == nil {
		return nil, ReplayResult{Feasible: false, Placements: map[string]string{}, Reason: "no feasible candidate subset"}
	}
	return best, bestResult
}

func enumerateCombinations(n, k int, visit func([]int) bool) bool {
	if k <= 0 || k > n {
		return false
	}
	indices := make([]int, k)
	var walk func(start, depth int) bool
	walk = func(start, depth int) bool {
		if depth == k {
			return visit(indices)
		}
		remaining := k - depth
		for i := start; i <= n-remaining; i++ {
			indices[depth] = i
			if walk(i+1, depth+1) {
				return true
			}
		}
		return false
	}
	return walk(0, 0)
}

func checkGlobalCooldown(view clusterView, opts ScaleDownOptions, now time.Time) (bool, time.Time, string) {
	cfg := cooldownConfig(opts)
	if opts.State != nil {
		return opts.State.ScaleDownBlocked(now, cfg)
	}
	lastAdd := view.LastScaleUpAt
	lastDelete := view.LastScaleDownAt
	if !lastAdd.IsZero() && opts.ScaleDownDelayAfterAdd > 0 {
		until := lastAdd.Add(opts.ScaleDownDelayAfterAdd)
		if now.Before(until) {
			return true, until, "scale-down delay after add"
		}
	}
	if !lastDelete.IsZero() && opts.ScaleDownDelayAfterDelete > 0 {
		until := lastDelete.Add(opts.ScaleDownDelayAfterDelete)
		if now.Before(until) {
			return true, until, "scale-down delay after delete"
		}
	}
	return false, time.Time{}, ""
}

func candidateNodeNames(view clusterView, unneeded map[string]bool, opts ScaleDownOptions) []string {
	if len(opts.Candidates) > 0 {
		known := map[string]bool{}
		for _, node := range view.Nodes {
			known[node.Name] = true
		}
		seen := map[string]bool{}
		out := make([]string, 0, len(opts.Candidates))
		for _, name := range opts.Candidates {
			if known[name] && !seen[name] {
				seen[name] = true
				out = append(out, name)
			}
		}
		sort.Strings(out)
		return out
	}
	out := make([]string, 0)
	for _, node := range view.Nodes {
		if unneeded[node.Name] {
			out = append(out, node.Name)
		}
	}
	sort.Strings(out)
	return out
}

func nodeEligibleForScaleDown(state *CooldownState, node string, now time.Time, opts ScaleDownOptions) (bool, time.Duration, string) {
	if state == nil {
		if opts.UnneededTime > 0 && !opts.AssumeUnneededStable {
			return false, 0, BlockUnneededTime
		}
		return true, 0, ""
	}
	return state.NodeEligible(node, now, cooldownConfig(opts))
}

func nodeIsUnneeded(node Node, opts ScaleDownOptions) bool {
	var used Resources
	for _, pod := range node.Pods {
		if pod.DaemonSetPod() || pod.MirrorPodPod() {
			continue
		}
		usage := pod.EffectiveUsage()
		used = used.Add(usage)
	}
	alloc := nodeResources(node)
	cpuOver := false
	memOver := false
	if alloc.CPU > 0 {
		cpuOver = float64(used.CPU)/float64(alloc.CPU) > opts.CPUUtilizationThreshold
	}
	if alloc.Memory > 0 {
		memOver = float64(used.Memory)/float64(alloc.Memory) > opts.MemoryUtilizationThreshold
	}
	return !cpuOver && !memOver
}

func staticNodeBlock(view clusterView, nodeName string) (NodeBlock, bool) {
	for _, node := range view.Nodes {
		if node.Name != nodeName {
			continue
		}
		for _, pod := range node.Pods {
			switch {
			case pod.DaemonSetPod():
				continue
			case pod.MirrorPodPod():
				return NodeBlock{Node: nodeName, Reason: BlockMirrorPod, Detail: describePod(pod)}, true
			case pod.HasLocalStorage():
				return NodeBlock{Node: nodeName, Reason: BlockLocalStorage, Detail: describePod(pod)}, true
			case pod.Orphan():
				return NodeBlock{Node: nodeName, Reason: BlockOrphanPod, Detail: describePod(pod)}, true
			}
		}
	}
	return NodeBlock{}, false
}

func filterMinGroupSize(view clusterView, candidates []string) ([]string, []NodeBlock) {
	groups := map[string]NodeGroup{}
	for _, g := range view.Groups {
		groups[g.Name] = g
	}
	current := map[string]int{}
	for _, g := range view.Groups {
		current[g.Name] = nodeGroupCount(view.Nodes, g)
	}
	removed := map[string]int{}
	selected := make([]string, 0, len(candidates))
	var blocked []NodeBlock
	for _, name := range candidates {
		var groupName string
		for _, node := range view.Nodes {
			if node.Name == name {
				groupName = nodeGroupName(node)
				break
			}
		}
		g, ok := groups[groupName]
		if !ok || g.MinSize <= 0 {
			selected = append(selected, name)
			continue
		}
		if current[g.Name]-removed[g.Name]-1 < g.MinSize {
			blocked = append(blocked, NodeBlock{Node: name, Reason: BlockMinGroupSize, Detail: fmt.Sprintf("group %s minSize=%d", g.Name, g.MinSize)})
			continue
		}
		removed[g.Name]++
		selected = append(selected, name)
	}
	return selected, blocked
}

func filterPDBFeasible(view clusterView, candidates []string) ([]string, []NodeBlock) {
	if len(view.PDBs) == 0 {
		return append([]string(nil), candidates...), nil
	}
	selected := make([]string, 0, len(candidates))
	var blocked []NodeBlock
	for _, name := range candidates {
		trial := append(append([]string(nil), selected...), name)
		if pdbViolation(view, trial) != "" {
			detail := pdbViolation(view, trial)
			blocked = append(blocked, NodeBlock{Node: name, Reason: BlockPDB, Detail: detail})
			continue
		}
		selected = trial
	}
	return selected, blocked
}

func pdbViolation(view clusterView, candidates []string) string {
	removed := map[string]bool{}
	for _, name := range candidates {
		removed[name] = true
	}
	for _, pdb := range view.PDBs {
		if pdb.MinAvailable <= 0 && pdb.MaxUnavailable <= 0 {
			continue
		}
		total := 0
		disrupted := 0
		for _, node := range view.Nodes {
			for _, pod := range node.Pods {
				if pod.DaemonSetPod() || pod.MirrorPodPod() {
					continue
				}
				if !pdbMatchesPod(pdb, pod) {
					continue
				}
				total++
				if removed[node.Name] {
					disrupted++
				}
			}
		}
		if pdb.MinAvailable > 0 && total-disrupted < int(pdb.MinAvailable) {
			return fmt.Sprintf("PDB %s allows %d disruptions but %d are requested", pdb.Name, maxInt(0, total-int(pdb.MinAvailable)), disrupted)
		}
		if pdb.MaxUnavailable > 0 && disrupted > int(pdb.MaxUnavailable) {
			return fmt.Sprintf("PDB %s allows %d disruptions but %d are requested", pdb.Name, pdb.MaxUnavailable, disrupted)
		}
	}
	return ""
}

func pdbMatchesPod(pdb PodDisruptionBudget, pod Pod) bool {
	if pdb.Namespace != "" && pdb.Namespace != pod.Namespace {
		return false
	}
	return matchLabelSelector(pdb.Selector, pod.Labels)
}

func maxInt(a, b int) int {
	if a > b {
		return a
	}
	return b
}

func replayConflictDetail(result ReplayResult) string {
	if len(result.Unplaced) > 0 {
		return result.Unplaced[0].String()
	}
	return result.Reason
}

// replayCandidateSet performs a full re-placement of all movable pods onto
// the surviving nodes. DaemonSet and static pods are removed with candidate
// nodes. Pods with local storage or no controller on candidate nodes are not
// safely evictable and make the replay fail.
func replayCandidateSet(view clusterView, candidates []string, opts ScaleDownOptions) ReplayResult {
	result := ReplayResult{Placements: map[string]string{}}
	removed := map[string]bool{}
	known := map[string]bool{}
	for _, node := range view.Nodes {
		known[node.Name] = true
	}
	for _, name := range candidates {
		if !known[name] {
			result.Reason = "unknown candidate node " + name
			return result
		}
		removed[name] = true
		result.RemovedNodes = append(result.RemovedNodes, name)
	}
	sort.Strings(result.RemovedNodes)
	if len(result.RemovedNodes) == 0 {
		result.Feasible = true
		return result
	}
	if violation := pdbViolation(view, result.RemovedNodes); violation != "" {
		result.Reason = violation
		return result
	}

	kept := make([]*schedulingNode, 0, len(view.Nodes))
	moved := make([]Pod, 0)
	for _, node := range view.Nodes {
		if removed[node.Name] {
			for _, pod := range node.Pods {
				if pod.DaemonSetPod() {
					continue
				}
				if pod.MirrorPodPod() {
					result.Unplaced = append(result.Unplaced, UnschedulablePod{Name: pod.Name, Namespace: pod.Namespace, Reason: BlockMirrorPod})
					continue
				}
				if pod.HasLocalStorage() {
					result.Unplaced = append(result.Unplaced, UnschedulablePod{Name: pod.Name, Namespace: pod.Namespace, Reason: BlockLocalStorage})
					continue
				}
				if pod.Orphan() {
					result.Unplaced = append(result.Unplaced, UnschedulablePod{Name: pod.Name, Namespace: pod.Namespace, Reason: BlockOrphanPod})
					continue
				}
				moved = append(moved, pod)
				result.Evacuated = append(result.Evacuated, describePod(pod))
			}
			continue
		}
		sn := newSchedulingNode(node, true)
		for _, pod := range node.Pods {
			if pod.DaemonSetPod() || pod.MirrorPodPod() || pod.HasLocalStorage() || pod.Orphan() {
				sn.addFixedPod(pod)
				result.Placements[podKey(pod)] = node.Name
				continue
			}
			if pod.EffectivePhase() == PodPending {
				sn.addFixedPod(pod)
				result.Placements[podKey(pod)] = node.Name
				continue
			}
			moved = append(moved, pod)
		}
		kept = append(kept, sn)
	}
	sort.Strings(result.Evacuated)
	place := placePods(moved, kept, policyBestFit)
	for key, node := range place.assignments {
		result.Placements[key] = node
	}
	result.Unplaced = append(result.Unplaced, place.unplaced...)
	result.Feasible = len(result.Unplaced) == 0
	if !result.Feasible {
		result.Reason = "movable pods cannot be fully re-placed on surviving nodes"
	}
	return result
}

// ReplayScaleDown verifies an explicit candidate set.
func ReplayScaleDown(cluster Cluster, candidates []string, opts ScaleDownOptions) (ReplayResult, error) {
	view := normalizeCluster(cluster)
	if len(candidates) == 0 {
		return ReplayResult{Feasible: true, Placements: map[string]string{}}, nil
	}
	result := replayCandidateSet(view, candidates, opts)
	if strings.HasPrefix(result.Reason, "unknown candidate") {
		return result, errors.New("autoscaler: " + result.Reason)
	}
	return result, nil
}

// SimulateScaleDown is an alias for ReplayScaleDown.
func SimulateScaleDown(cluster Cluster, candidates []string, opts ScaleDownOptions) (ReplayResult, error) {
	return ReplayScaleDown(cluster, candidates, opts)
}

// ScaleDown is an alias for PlanScaleDown.
func ScaleDown(cluster Cluster, now time.Time, opts ScaleDownOptions) (ScaleDownPlan, error) {
	return PlanScaleDown(cluster, now, opts)
}

// PlanScaleDownAt uses opts.Now (falling back to the snapshot clock) for a
// one-shot plan.
func PlanScaleDownAt(cluster Cluster, opts ScaleDownOptions) (ScaleDownPlan, error) {
	now := opts.Now
	if now.IsZero() {
		now = cluster.Now
	}
	return PlanScaleDown(cluster, now, opts)
}
