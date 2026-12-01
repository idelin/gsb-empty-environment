package scheduler

import (
	"fmt"
	"sort"
)

const (
	PluginResourceFit        = "ResourceFit"
	PluginBalancedAllocation = "BalancedAllocation"
	PluginTaintToleration    = "TaintToleration"
	PluginPodAffinity        = "PodAffinity"
	PluginPodAntiAffinity    = "PodAntiAffinity"
	PluginTopologySpread     = "TopologySpread"
)

// ScorePlugin is the extension point for node scoring. Raw scores are clamped
// to [0, 100] before weighted normalization.
type ScorePlugin interface {
	Name() string
	Score(snapshot *Snapshot, pod *Pod, node *Node) int64
}

// Config controls scoring weights and preemption search. A nil Weights map uses
// equal defaults for all built-in plugins. Explicit zero or negative weights
// disable a plugin. Custom plugins default to weight one.
type Config struct {
	Weights               map[string]int
	ScorePlugins          []ScorePlugin
	PreemptionSearchLimit int
}

type pluginEntry struct {
	plugin ScorePlugin
	weight int
}

// Framework evaluates pods against immutable snapshots.
type Framework struct {
	entries               []pluginEntry
	preemptionSearchLimit int
	configured            bool
}

// NewFramework creates a framework. Multiple Config values are merged in order.
func NewFramework(configs ...Config) *Framework {
	weights := map[string]int{
		PluginResourceFit:        1,
		PluginBalancedAllocation: 1,
		PluginTaintToleration:    1,
		PluginPodAffinity:        1,
		PluginPodAntiAffinity:    1,
		PluginTopologySpread:     1,
	}
	custom := make([]ScorePlugin, 0)
	searchLimit := 2_000_000
	for _, config := range configs {
		for name, weight := range config.Weights {
			weights[name] = weight
		}
		custom = append(custom, config.ScorePlugins...)
		if config.PreemptionSearchLimit > 0 {
			searchLimit = config.PreemptionSearchLimit
		}
	}

	plugins := map[string]ScorePlugin{
		PluginResourceFit:        resourceFitPlugin{},
		PluginBalancedAllocation: balancedAllocationPlugin{},
		PluginTaintToleration:    taintTolerationPlugin{},
		PluginPodAffinity:        podAffinityPlugin{},
		PluginPodAntiAffinity:    podAntiAffinityPlugin{},
		PluginTopologySpread:     topologySpreadPlugin{},
	}
	for _, plugin := range custom {
		if plugin == nil || plugin.Name() == "" {
			continue
		}
		plugins[plugin.Name()] = plugin
	}
	names := make([]string, 0, len(plugins))
	for name := range plugins {
		names = append(names, name)
	}
	sort.Strings(names)
	entries := make([]pluginEntry, 0, len(names))
	for _, name := range names {
		weight := weights[name]
		if weight <= 0 {
			continue
		}
		entries = append(entries, pluginEntry{plugin: plugins[name], weight: weight})
	}

	return &Framework{
		entries:               entries,
		preemptionSearchLimit: searchLimit,
		configured:            true,
	}
}

// NewScheduler is an alias for NewFramework.
func NewScheduler(configs ...Config) *Framework {
	return NewFramework(configs...)
}

// New is a short alias for NewFramework.
func New(configs ...Config) *Framework {
	return NewFramework(configs...)
}

func (f *Framework) orDefault() *Framework {
	if f == nil || !f.configured {
		return NewFramework()
	}
	return f
}

// Filter evaluates every node in deterministic node-name order.
func (f *Framework) Filter(snapshot *Snapshot, pod *Pod) *FilterResult {
	f = f.orDefault()
	return f.filterResult(snapshot, pod)
}

// FilterNodes returns feasible node names and rejection reasons keyed by node.
func (f *Framework) FilterNodes(snapshot *Snapshot, pod *Pod) ([]string, map[string][]string) {
	result := f.Filter(snapshot, pod)
	return append([]string(nil), result.Feasible...), result.Rejected
}

// NodeFeasible checks one node.
func (f *Framework) NodeFeasible(snapshot *Snapshot, pod *Pod, nodeName string) (bool, []string) {
	if snapshot == nil || pod == nil || pod.Key() == "" {
		return false, []string{"invalid snapshot or pod"}
	}
	reasons := filterNode(snapshot, pod, nodeName)
	return len(reasons) == 0, reasons
}

// ScoreNode scores one node. Scores are normalized to [0, 100].
func (f *Framework) ScoreNode(snapshot *Snapshot, pod *Pod, nodeName string) (NodeScore, error) {
	f = f.orDefault()
	if snapshot == nil || pod == nil || pod.Key() == "" {
		return NodeScore{}, fmt.Errorf("%w: pod and snapshot are required", ErrInvalidInput)
	}
	node, ok := snapshot.viewNode(nodeName)
	if !ok {
		return NodeScore{}, fmt.Errorf("%w: node %q", ErrNodeNotFound, nodeName)
	}
	return f.scoreNode(snapshot, pod, node), nil
}

// ScoreNodes scores the supplied nodes and returns them best-first. A nil or
// empty node slice scores all snapshot nodes.
func (f *Framework) ScoreNodes(snapshot *Snapshot, pod *Pod, nodes []string) ([]NodeScore, error) {
	f = f.orDefault()
	if snapshot == nil || pod == nil || pod.Key() == "" {
		return nil, fmt.Errorf("%w: pod and snapshot are required", ErrInvalidInput)
	}
	if len(nodes) == 0 {
		nodes = snapshot.nodeNames
	}
	scores := make([]NodeScore, 0, len(nodes))
	seen := make(map[string]bool, len(nodes))
	for _, nodeName := range nodes {
		if seen[nodeName] {
			continue
		}
		seen[nodeName] = true
		node, ok := snapshot.viewNode(nodeName)
		if !ok {
			return nil, fmt.Errorf("%w: node %q", ErrNodeNotFound, nodeName)
		}
		scores = append(scores, f.scoreNode(snapshot, pod, node))
	}
	sortNodeScores(scores)
	return scores, nil
}

// Score is an alias for ScoreNodes.
func (f *Framework) Score(snapshot *Snapshot, pod *Pod, nodes []string) ([]NodeScore, error) {
	return f.ScoreNodes(snapshot, pod, nodes)
}

// RankNodes is an alias for ScoreNodes.
func (f *Framework) RankNodes(snapshot *Snapshot, pod *Pod, nodes []string) ([]NodeScore, error) {
	return f.ScoreNodes(snapshot, pod, nodes)
}

func (f *Framework) scoreNode(snapshot *Snapshot, pod *Pod, node *Node) NodeScore {
	result := NodeScore{
		Node:    node.Name,
		Plugins: make([]PluginScore, 0, len(f.entries)),
	}
	scoringPod := pod.Clone()
	totalWeight := 0
	for _, entry := range f.entries {
		raw := entry.plugin.Score(snapshot, scoringPod, node.Clone())
		if raw < 0 {
			raw = 0
		}
		if raw > 100 {
			raw = 100
		}
		totalWeight += entry.weight
		result.Plugins = append(result.Plugins, PluginScore{
			Name:     entry.plugin.Name(),
			Weight:   entry.weight,
			Raw:      raw,
			Weighted: raw * int64(entry.weight),
		})
	}
	var weightedSum int64
	for _, item := range result.Plugins {
		weightedSum += item.Weighted
	}
	if totalWeight > 0 {
		result.Score = weightedSum / int64(totalWeight)
	}
	return result
}

func sortNodeScores(scores []NodeScore) {
	sort.SliceStable(scores, func(i, j int) bool {
		if scores[i].Score != scores[j].Score {
			return scores[i].Score > scores[j].Score
		}
		left := scores[i].Plugins
		right := scores[j].Plugins
		limit := len(left)
		if len(right) < limit {
			limit = len(right)
		}
		for index := 0; index < limit; index++ {
			if left[index].Name != right[index].Name {
				return left[index].Name < right[index].Name
			}
			if left[index].Raw != right[index].Raw {
				return left[index].Raw > right[index].Raw
			}
		}
		return scores[i].Node < scores[j].Node
	})
}

type resourceFitPlugin struct{}

func (resourceFitPlugin) Name() string { return PluginResourceFit }

func (resourceFitPlugin) Score(snapshot *Snapshot, pod *Pod, node *Node) int64 {
	ratios := utilizationRatios(snapshot, pod, node)
	if len(ratios) == 0 {
		return 100
	}
	var total int64
	for _, ratio := range ratios {
		total += ratio
	}
	average := total / int64(len(ratios))
	if average > 100 {
		average = 100
	}
	return 100 - average
}

type balancedAllocationPlugin struct{}

func (balancedAllocationPlugin) Name() string { return PluginBalancedAllocation }

func (balancedAllocationPlugin) Score(snapshot *Snapshot, pod *Pod, node *Node) int64 {
	ratios := utilizationRatios(snapshot, pod, node)
	if len(ratios) == 0 {
		return 100
	}
	var total int64
	for _, ratio := range ratios {
		total += ratio
	}
	average := total / int64(len(ratios))
	var deviation int64
	for _, ratio := range ratios {
		if ratio > average {
			deviation += ratio - average
		} else {
			deviation += average - ratio
		}
	}
	deviation /= int64(len(ratios))
	penalty := deviation * 2
	if penalty > 100 {
		penalty = 100
	}
	return 100 - penalty
}

func utilizationRatios(snapshot *Snapshot, pod *Pod, node *Node) []int64 {
	used := make(Resources)
	targetPresent := false
	for _, existing := range snapshot.viewPodsOnNode(node.Name) {
		used = used.Add(existing.Requests)
		if existing.Key() == pod.Key() {
			targetPresent = true
		}
	}
	if !targetPresent {
		used = used.Add(pod.Requests)
	}
	names := make(map[ResourceName]struct{}, len(used)+len(node.Allocatable))
	for name := range used {
		names[name] = struct{}{}
	}
	for name := range node.Allocatable {
		names[name] = struct{}{}
	}
	ratios := make([]int64, 0, len(names))
	for name := range names {
		amount := used[name]
		capacity := node.Allocatable[name]
		if amount <= 0 && capacity <= 0 {
			continue
		}
		if capacity <= 0 {
			ratios = append(ratios, 200)
			continue
		}
		ratio := amount * 100 / capacity
		if ratio > 200 {
			ratio = 200
		}
		ratios = append(ratios, ratio)
	}
	sort.Slice(ratios, func(i, j int) bool { return ratios[i] < ratios[j] })
	return ratios
}

type taintTolerationPlugin struct{}

func (taintTolerationPlugin) Name() string { return PluginTaintToleration }

func (taintTolerationPlugin) Score(_ *Snapshot, pod *Pod, node *Node) int64 {
	score := int64(100)
	for _, taint := range node.Taints {
		if taint.Effect == TaintEffectPreferNoSchedule && !pod.ToleratesTaint(taint) {
			score -= 20
		}
	}
	if score < 0 {
		return 0
	}
	return score
}

type podAffinityPlugin struct{}

func (podAffinityPlugin) Name() string { return PluginPodAffinity }

func (podAffinityPlugin) Score(snapshot *Snapshot, pod *Pod, node *Node) int64 {
	if pod.Affinity == nil || pod.Affinity.PodAffinity == nil {
		return 0
	}
	terms := pod.Affinity.PodAffinity.Preferred
	if len(terms) == 0 {
		return 0
	}
	var weighted, totalWeight int64
	for _, weightedTerm := range terms {
		weight := weightedTerm.Weight
		if weight <= 0 {
			continue
		}
		count := int64(countMatchingPodsInDomain(snapshot, pod, node, weightedTerm.Term))
		signal := count * 20
		if signal > 100 {
			signal = 100
		}
		weighted += int64(weight) * signal
		totalWeight += int64(weight)
	}
	if totalWeight == 0 {
		return 0
	}
	return weighted / totalWeight
}

type podAntiAffinityPlugin struct{}

func (podAntiAffinityPlugin) Name() string { return PluginPodAntiAffinity }

func (podAntiAffinityPlugin) Score(snapshot *Snapshot, pod *Pod, node *Node) int64 {
	if pod.Affinity == nil || pod.Affinity.PodAntiAffinity == nil {
		return 0
	}
	terms := pod.Affinity.PodAntiAffinity.Preferred
	if len(terms) == 0 {
		return 0
	}
	var weighted, totalWeight int64
	for _, weightedTerm := range terms {
		weight := weightedTerm.Weight
		if weight <= 0 {
			continue
		}
		count := int64(countMatchingPodsInDomain(snapshot, pod, node, weightedTerm.Term))
		penalty := count * 20
		if penalty > 100 {
			penalty = 100
		}
		weighted += int64(weight) * (100 - penalty)
		totalWeight += int64(weight)
	}
	if totalWeight == 0 {
		return 0
	}
	return weighted / totalWeight
}

func countMatchingPodsInDomain(snapshot *Snapshot, target *Pod, node *Node, term PodAffinityTerm) int {
	if term.TopologyKey == "" {
		return 0
	}
	domain, ok := node.Labels[term.TopologyKey]
	if !ok || domain == "" {
		return 0
	}
	count := 0
	for _, candidate := range boundPods(snapshot) {
		if candidate.Key() == target.Key() {
			continue
		}
		if !termMatchesPod(snapshot, target.Namespace, term, candidate) {
			continue
		}
		candidateNode, ok := snapshot.viewNode(candidate.NodeName)
		if !ok {
			continue
		}
		if candidateDomain := candidateNode.Labels[term.TopologyKey]; candidateDomain == domain {
			count++
		}
	}
	return count
}

type topologySpreadPlugin struct{}

func (topologySpreadPlugin) Name() string { return PluginTopologySpread }

func (topologySpreadPlugin) Score(snapshot *Snapshot, pod *Pod, node *Node) int64 {
	if len(pod.TopologySpreadConstraints) == 0 {
		return 0
	}
	var total int64
	scored := int64(0)
	for _, constraint := range pod.TopologySpreadConstraints {
		if constraint.TopologyKey == "" {
			continue
		}
		counts, domains := topologyCountsExcluding(snapshot, constraint.TopologyKey, constraint.LabelSelector, pod.Key())
		domain, ok := node.Labels[constraint.TopologyKey]
		if !ok || domain == "" {
			continue
		}
		if _, exists := counts[domain]; !exists {
			counts[domain] = 0
			domains = append(domains, domain)
			sort.Strings(domains)
		}
		if constraint.LabelSelector.Matches(pod.Labels) {
			counts[domain]++
		}
		minDomains := constraint.MinDomains
		if minDomains <= 0 {
			minDomains = 1
		}
		minimum := 0
		if len(domains) >= minDomains {
			minimum = counts[domains[0]]
			for _, item := range domains[1:] {
				if counts[item] < minimum {
					minimum = counts[item]
				}
			}
		}
		maximum := 0
		for _, item := range domains {
			if counts[item] > maximum {
				maximum = counts[item]
			}
		}
		skew := maximum - minimum
		penalty := int64(skew * 10)
		if penalty > 100 {
			penalty = 100
		}
		total += 100 - penalty
		scored++
	}
	if scored == 0 {
		return 0
	}
	return total / scored
}
