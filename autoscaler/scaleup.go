package autoscaler

import (
	"errors"
	"fmt"
	"hash/fnv"
	"sort"
	"strconv"
	"strings"
)

// Expander selects among feasible node-group options.
type Expander string

const (
	// ExpanderOptimal minimizes added nodes first, then waste and price.
	ExpanderOptimal Expander = "optimal"
	// ExpanderBestFit is an alias for ExpanderOptimal.
	ExpanderBestFit Expander = "best-fit"
	// ExpanderLeastWaste minimizes the fraction of unused resources on new nodes.
	ExpanderLeastWaste Expander = "least-waste"
	// ExpanderPrice minimizes total price, then node count and waste.
	ExpanderPrice Expander = "price"
	// ExpanderMostPods maximizes scheduled pods, then minimizes node count.
	ExpanderMostPods Expander = "most-pods"
	// ExpanderRandom chooses deterministically using RandomSeed.
	ExpanderRandom Expander = "random"
)

// ScaleUpOptions configures scale-up planning.
type ScaleUpOptions struct {
	Expander            Expander
	RandomSeed          int64
	UseExistingCapacity bool
	MaxNodesToAdd       int
	AllowPartial        bool
}

// GroupEstimate is the scale-up result for one node group.
type GroupEstimate struct {
	NodeGroup       string
	CurrentSize     int
	Slots           int
	NodesToAdd      int
	Feasible        bool
	ScheduledPods   int
	TotalPods       int
	UnsupportedPods int
	Waste           float64
	Cost            float64
	NewNodes        []Node
	Placements      map[string]string
	Unscheduled     []UnschedulablePod
	Reason          string
}

// ScaleUpPlan is the selected expansion.
type ScaleUpPlan struct {
	Feasible     bool
	NodeGroup    string
	NodesToAdd   int
	NewNodes     []Node
	Placements   map[string]string
	Unscheduled  []UnschedulablePod
	Rejections   []PodRejection
	Alternatives []GroupEstimate
	Reason       string
}

// ScaleUp estimates the node group and node count for the supplied pending
// pods. If pending is nil, pending pods in the cluster snapshot are used.
func PlanScaleUp(cluster Cluster, pending []Pod, opts ScaleUpOptions) (ScaleUpPlan, error) {
	view := normalizeCluster(cluster)
	if len(pending) == 0 {
		pending = view.Pending
	}
	plan := ScaleUpPlan{Placements: map[string]string{}}
	if len(view.Groups) == 0 {
		return plan, errors.New("autoscaler: at least one node group is required")
	}
	filtered, rejected := FilterPendingPods(pending, view.Groups)
	plan.Rejections = rejected
	if len(filtered) == 0 {
		if len(pending) == 0 {
			plan.Feasible = true
			plan.Reason = "no pending pods"
		} else {
			plan.Feasible = false
			plan.Reason = "no pending pod can benefit from adding nodes"
		}
		return plan, nil
	}

	for _, group := range view.Groups {
		plan.Alternatives = append(plan.Alternatives, estimateGroup(view, group, filtered, opts))
	}

	chosen := chooseEstimate(plan.Alternatives, opts)
	if chosen == nil {
		plan.Reason = "no node group can host the pending pods"
		plan.Unscheduled = unscheduledFromEstimates(plan.Alternatives, filtered)
		return plan, nil
	}
	plan.Feasible = chosen.Feasible
	plan.NodeGroup = chosen.NodeGroup
	plan.NodesToAdd = chosen.NodesToAdd
	plan.NewNodes = chosen.NewNodes
	plan.Placements = chosen.Placements
	plan.Unscheduled = unscheduledForEstimate(chosen, filtered)
	plan.Reason = chosen.Reason
	if len(plan.Unscheduled) > 0 && chosen.NodesToAdd == 0 {
		plan.Feasible = false
	}
	return plan, nil
}

// PlanScaleUp is also available under the shorter name EstimateScaleUp.
func EstimateScaleUp(cluster Cluster, pending []Pod, opts ScaleUpOptions) (ScaleUpPlan, error) {
	return PlanScaleUp(cluster, pending, opts)
}

func estimateGroup(view clusterView, group NodeGroup, allPending []Pod, opts ScaleUpOptions) GroupEstimate {
	current := nodeGroupCount(view.Nodes, group)
	slots := groupSlots(group, current)
	supported := make([]Pod, 0, len(allPending))
	for _, p := range allPending {
		if templateSupportsPod(group, p) {
			supported = append(supported, p)
		}
	}
	est := GroupEstimate{
		NodeGroup:       group.Name,
		CurrentSize:     current,
		Slots:           slots,
		TotalPods:       len(allPending),
		UnsupportedPods: len(allPending) - len(supported),
		Placements:      map[string]string{},
	}
	if len(supported) == 0 {
		est.Reason = "node template does not support any pending pod"
		return est
	}
	capacity := group.TemplateResources()
	lower := lowerBoundNodes(supported, capacity, group.Template.MaxPods)
	if lower < 0 {
		est.Reason = "node template lacks capacity for a requested resource"
		return est
	}
	for _, p := range supported {
		if !p.Requests.Fits(capacity) {
			est.Reason = "at least one pod requests more than a single node template provides"
			est.Unscheduled = append(est.Unscheduled, UnschedulablePod{Name: p.Name, Namespace: p.Namespace, Reason: est.Reason})
			return est
		}
	}
	minAdd := 0
	if current < group.MinSize {
		minAdd = group.MinSize - current
	}
	if lower < minAdd {
		lower = minAdd
	}
	limit := slots
	if opts.MaxNodesToAdd > 0 && opts.MaxNodesToAdd < limit {
		limit = opts.MaxNodesToAdd
	}
	if lower > limit {
		est.Reason = fmt.Sprintf("node group maximum size reached (current=%d max=%d)", current, group.MaxSize)
		if limit > 0 {
			newNodes := buildNewNodesForPods(group, view.Nodes, limit, supported)
			nodes := buildScaleUpNodes(view, newNodes, opts.UseExistingCapacity)
			result := placePods(supported, nodes, policyBestFit)
			est.NodesToAdd = limit
			est.NewNodes = newNodes
			est.Placements = result.assignments
			est.ScheduledPods = result.placedCount
			est.Waste = schedulingNodesWaste(nodes, limit)
			est.Cost = float64(limit) * group.EffectivePrice()
			est.Unscheduled = append([]UnschedulablePod(nil), result.unplaced...)
		} else {
			est.Unscheduled = append(est.Unscheduled, UnschedulablePod{Reason: "maximum node group size reached"})
		}
		est.Unscheduled = append(est.Unscheduled, unsupportedPods(allPending, supported, "node template does not support pod")...)
		return est
	}

	bestPlaced := 0
	bestNodes := 0
	start := lower
	if opts.UseExistingCapacity {
		start = 0
	}
	// A useful upper bound: every pod can at worst occupy its own node.
	upper := len(supported)
	if minAdd > upper {
		upper = minAdd
	}
	if upper < lower {
		upper = lower
	}
	if upper > limit {
		upper = limit
	}
	for n := start; n <= upper; n++ {
		newNodes := buildNewNodesForPods(group, view.Nodes, n, supported)
		nodes := buildScaleUpNodes(view, newNodes, opts.UseExistingCapacity)
		result := placePods(supported, nodes, policyBestFit)
		if result.placedCount > bestPlaced {
			bestPlaced = result.placedCount
			bestNodes = n
		}
		if len(result.unplaced) == 0 {
			est.NodesToAdd = n
			est.NewNodes = newNodes
			est.Placements = result.assignments
			est.Feasible = est.UnsupportedPods == 0
			est.ScheduledPods = result.placedCount
			est.Waste = schedulingNodesWaste(nodes, n)
			est.Cost = float64(n) * group.EffectivePrice()
			if !est.Feasible {
				est.Reason = "some pending pods cannot run on this node template"
			}
			est.Unscheduled = unsupportedPods(allPending, supported, "node template does not support pod")
			return est
		}
	}
	est.NodesToAdd = bestNodes
	est.ScheduledPods = bestPlaced
	est.Cost = float64(bestNodes) * group.EffectivePrice()
	est.Reason = "node group maximum size reached before all pods fit"
	est.Feasible = false
	if bestNodes > 0 {
		newNodes := buildNewNodesForPods(group, view.Nodes, bestNodes, supported)
		nodes := buildScaleUpNodes(view, newNodes, opts.UseExistingCapacity)
		result := placePods(supported, nodes, policyBestFit)
		est.NewNodes = newNodes
		est.Placements = result.assignments
		est.Waste = schedulingNodesWaste(nodes, bestNodes)
		est.Unscheduled = result.unplaced
	} else {
		est.Unscheduled = append(est.Unscheduled, UnschedulablePod{Reason: "maximum node group size reached"})
	}
	est.Unscheduled = append(est.Unscheduled, unsupportedPods(allPending, supported, "node template does not support pod")...)
	return est
}

func groupSlots(group NodeGroup, current int) int {
	maxSize := group.MaxSize
	if group.Unlimited || maxSize < 0 {
		return int(^uint(0) >> 1)
	}
	slots := maxSize - current
	if slots < 0 {
		return 0
	}
	return slots
}

func buildScaleUpNodes(view clusterView, newNodes []Node, useExisting bool) []*schedulingNode {
	nodes := make([]*schedulingNode, 0, len(view.Nodes)+len(newNodes))
	for _, node := range view.Nodes {
		nodes = append(nodes, initSchedulingNode(node, nil, useExisting))
	}
	for _, node := range newNodes {
		nodes = append(nodes, initSchedulingNode(node, nil, true))
	}
	return nodes
}

func buildNewNodes(group NodeGroup, existing []Node, count int) []Node {
	return buildNewNodesForPods(group, existing, count, nil)
}

func buildNewNodesForPods(group NodeGroup, existing []Node, count int, pods []Pod) []Node {
	if count <= 0 {
		return nil
	}
	existingNames := map[string]bool{}
	for _, node := range existing {
		existingNames[node.Name] = true
	}
	zones := orderedZones(group, existing, pods)
	out := make([]Node, 0, count)
	for i := 0; i < count; i++ {
		zone := ""
		if len(zones) > 0 {
			zone = zones[i%len(zones)]
		}
		name := group.Name + "-new-" + strconv.Itoa(i+1)
		for existingNames[name] {
			name += "-x"
		}
		existingNames[name] = true
		labels := groupTemplateLabels(group)
		if _, ok := labels["cluster-autoscaler/node-group"]; !ok {
			labels["cluster-autoscaler/node-group"] = group.Name
		}
		if zone != "" {
			labels["topology.kubernetes.io/zone"] = zone
			labels["failure-domain.beta.kubernetes.io/zone"] = zone
		}
		labels["kubernetes.io/hostname"] = name
		labels["topology.kubernetes.io/hostname"] = name
		out = append(out, Node{
			Name:        name,
			NodeGroup:   group.Name,
			Allocatable: group.TemplateResources(),
			Capacity:    group.TemplateResources(),
			Labels:      labels,
			Zone:        zone,
			Taints:      mergedTaints(group.Template.Taints, group.Taints),
			Ready:       true,
			MaxPods:     group.Template.MaxPods,
		})
	}
	return out
}

func orderedZones(group NodeGroup, existing []Node, pods []Pod) []string {
	base := append([]string(nil), group.Zones...)
	if group.Template.Zone != "" {
		return []string{group.Template.Zone}
	}
	if len(base) == 0 {
		return []string{""}
	}
	demand := map[string]int{}
	for _, p := range pods {
		for _, zone := range podRequiredZones(p) {
			for _, candidate := range base {
				if candidate == zone {
					demand[zone]++
				}
			}
		}
	}
	existingCounts := map[string]int{}
	for _, node := range existing {
		if zone := nodeZone(node.Labels); zone != "" {
			existingCounts[zone]++
		}
	}
	sort.SliceStable(base, func(i, j int) bool {
		di, dj := demand[base[i]], demand[base[j]]
		if di != dj {
			return di > dj
		}
		ci, cj := existingCounts[base[i]], existingCounts[base[j]]
		if ci != cj {
			return ci < cj
		}
		return base[i] < base[j]
	})
	return base
}

func podRequiredZones(p Pod) []string {
	seen := map[string]bool{}
	add := func(zone string) {
		if zone != "" {
			seen[zone] = true
		}
	}
	for _, zone := range p.VolumeZones {
		add(zone)
	}
	for _, key := range []string{"topology.kubernetes.io/zone", "failure-domain.beta.kubernetes.io/zone", "zone"} {
		add(p.NodeSelector[key])
	}
	collect := func(affinity *NodeAffinity) {
		if affinity == nil {
			return
		}
		for _, term := range affinity.Required {
			for _, expr := range term.MatchExpressions {
				if !strings.Contains(strings.ToLower(expr.Key), "zone") {
					continue
				}
				if strings.EqualFold(expr.Operator, "In") || expr.Operator == "" {
					for _, value := range expr.Values {
						add(value)
					}
				}
			}
		}
	}
	collect(requiredNodeAffinity(p))
	collect(p.VolumeNodeAffinity)
	out := make([]string, 0, len(seen))
	for zone := range seen {
		out = append(out, zone)
	}
	sort.Strings(out)
	return out
}

func schedulingNodesWaste(nodes []*schedulingNode, newCount int) float64 {
	if newCount <= 0 {
		return 0
	}
	var alloc, used Resources
	start := len(nodes) - newCount
	for i := start; i < len(nodes); i++ {
		if i < 0 || !nodes[i].target {
			continue
		}
		alloc = alloc.Add(nodes[i].alloc)
		used = used.Add(nodes[i].used)
	}
	return alloc.WasteRatio(used)
}

func unsupportedPods(all, supported []Pod, reason string) []UnschedulablePod {
	supportedKeys := map[string]bool{}
	for _, p := range supported {
		supportedKeys[podKey(p)] = true
	}
	out := make([]UnschedulablePod, 0)
	for _, p := range all {
		if !supportedKeys[podKey(p)] {
			out = append(out, UnschedulablePod{Name: p.Name, Namespace: p.Namespace, Reason: reason})
		}
	}
	return out
}

func unscheduledForEstimate(est *GroupEstimate, all []Pod) []UnschedulablePod {
	out := append([]UnschedulablePod(nil), est.Unscheduled...)
	// Add unsupported pods by name; estimateGroup already tracks the count.
	seen := map[string]bool{}
	for _, u := range out {
		seen[u.Namespace+"/"+u.Name] = true
	}
	for _, p := range all {
		if !templateSupportsPodByEstimate(est, p) {
			key := p.Namespace + "/" + p.Name
			if !seen[key] {
				out = append(out, UnschedulablePod{Name: p.Name, Namespace: p.Namespace, Reason: "node template does not support pod"})
				seen[key] = true
			}
		}
	}
	return out
}

func templateSupportsPodByEstimate(est *GroupEstimate, p Pod) bool {
	// Placement presence is the authoritative signal. Unsupported pods are
	// those that never appear in Placements and are not reported as unplaced.
	if est.Placements != nil {
		if _, ok := est.Placements[podKey(p)]; ok {
			return true
		}
	}
	for _, u := range est.Unscheduled {
		if u.Name == p.Name && u.Namespace == p.Namespace {
			return true
		}
	}
	return false
}

func unscheduledFromEstimates(estimates []GroupEstimate, all []Pod) []UnschedulablePod {
	best := 0
	var bestEst *GroupEstimate
	for i := range estimates {
		if estimates[i].ScheduledPods >= best {
			best = estimates[i].ScheduledPods
			bestEst = &estimates[i]
		}
	}
	if bestEst == nil {
		return nil
	}
	return unscheduledForEstimate(bestEst, all)
}

func chooseEstimate(estimates []GroupEstimate, opts ScaleUpOptions) *GroupEstimate {
	if len(estimates) == 0 {
		return nil
	}
	best := 0
	for i := 1; i < len(estimates); i++ {
		if estimateBetter(estimates[i], estimates[best], opts) {
			best = i
		}
	}
	if estimates[best].ScheduledPods == 0 {
		return nil
	}
	// A partial estimate is still returned so the caller can inspect why no
	// full expansion exists; the plan's Feasible field remains false.
	return &estimates[best]
}

func estimateBetter(a, b GroupEstimate, opts ScaleUpOptions) bool {
	if a.Feasible != b.Feasible {
		return a.Feasible
	}
	if !a.Feasible && a.ScheduledPods != b.ScheduledPods {
		return a.ScheduledPods > b.ScheduledPods
	}
	expander := Expander(strings.ToLower(strings.TrimSpace(string(opts.Expander))))
	if expander == "" || expander == ExpanderBestFit {
		expander = ExpanderOptimal
	}
	switch expander {
	case ExpanderLeastWaste:
		if a.Waste != b.Waste {
			return a.Waste < b.Waste
		}
		if a.NodesToAdd != b.NodesToAdd {
			return a.NodesToAdd < b.NodesToAdd
		}
		if a.Cost != b.Cost {
			return a.Cost < b.Cost
		}
	case ExpanderPrice:
		if a.Cost != b.Cost {
			return a.Cost < b.Cost
		}
		if a.NodesToAdd != b.NodesToAdd {
			return a.NodesToAdd < b.NodesToAdd
		}
		if a.Waste != b.Waste {
			return a.Waste < b.Waste
		}
	case ExpanderMostPods:
		if a.ScheduledPods != b.ScheduledPods {
			return a.ScheduledPods > b.ScheduledPods
		}
		if a.NodesToAdd != b.NodesToAdd {
			return a.NodesToAdd < b.NodesToAdd
		}
		if a.Waste != b.Waste {
			return a.Waste < b.Waste
		}
	case ExpanderRandom:
		ha := deterministicHash(a.NodeGroup, opts.RandomSeed)
		hb := deterministicHash(b.NodeGroup, opts.RandomSeed)
		if ha != hb {
			return ha < hb
		}
	case ExpanderOptimal:
		if a.NodesToAdd != b.NodesToAdd {
			return a.NodesToAdd < b.NodesToAdd
		}
		if a.Waste != b.Waste {
			return a.Waste < b.Waste
		}
		if a.Cost != b.Cost {
			return a.Cost < b.Cost
		}
	default:
		if a.NodesToAdd != b.NodesToAdd {
			return a.NodesToAdd < b.NodesToAdd
		}
	}
	return a.NodeGroup < b.NodeGroup
}

func deterministicHash(value string, seed int64) uint64 {
	h := fnv.New64a()
	_, _ = h.Write([]byte(value))
	_, _ = h.Write([]byte(strconv.FormatInt(seed, 10)))
	return h.Sum64()
}

// DefaultScaleUpOptions returns the package defaults.
func DefaultScaleUpOptions() ScaleUpOptions {
	return ScaleUpOptions{Expander: ExpanderOptimal}
}

// SimulateScaleUp is an alias for PlanScaleUp.
func SimulateScaleUp(cluster Cluster, pending []Pod, opts ScaleUpOptions) (ScaleUpPlan, error) {
	return PlanScaleUp(cluster, pending, opts)
}

// ScaleUp is an alias for PlanScaleUp.
func ScaleUp(cluster Cluster, pending []Pod, opts ScaleUpOptions) (ScaleUpPlan, error) {
	return PlanScaleUp(cluster, pending, opts)
}

// PlanScaleUpForGroups is a convenience wrapper for callers that only
// maintain node groups and pending pods (no existing-node snapshot).
func PlanScaleUpForGroups(pending []Pod, groups []NodeGroup, opts ScaleUpOptions) (ScaleUpPlan, error) {
	return PlanScaleUp(Cluster{PendingPods: pending, NodeGroups: groups}, pending, opts)
}

// PlanScaleUpWithNodes is a convenience wrapper accepting existing nodes,
// pending pods, and node groups directly.
func PlanScaleUpWithNodes(nodes []Node, pending []Pod, groups []NodeGroup, opts ScaleUpOptions) (ScaleUpPlan, error) {
	return PlanScaleUp(Cluster{Nodes: nodes, PendingPods: pending, NodeGroups: groups}, pending, opts)
}
