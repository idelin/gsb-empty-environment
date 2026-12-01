package scheduler

import (
	"fmt"
	"sort"
)

// FilterResult contains the feasible nodes and deterministic rejection reasons
// for every node that failed.
type FilterResult struct {
	Feasible []string
	Rejected map[string][]string
}

// Valid reports whether at least one node passed all predicates.
func (r *FilterResult) Valid() bool {
	return r != nil && len(r.Feasible) > 0
}

func (f *Framework) filterResult(snapshot *Snapshot, pod *Pod) *FilterResult {
	result := &FilterResult{
		Feasible: make([]string, 0),
		Rejected: make(map[string][]string),
	}
	if snapshot == nil || pod == nil || pod.Key() == "" {
		return result
	}
	for _, nodeName := range snapshot.nodeNames {
		reasons := filterNode(snapshot, pod, nodeName)
		if len(reasons) == 0 {
			result.Feasible = append(result.Feasible, nodeName)
			continue
		}
		result.Rejected[nodeName] = reasons
	}
	return result
}

func filterNode(snapshot *Snapshot, pod *Pod, nodeName string) []string {
	txn := snapshot.Txn()
	if _, exists := txn.viewPod(pod.Key()); exists {
		_ = txn.Evict(pod.Key())
	}
	target := pod.Clone()
	target.NodeName = nodeName
	if err := txn.Bind(target); err != nil {
		return []string{err.Error()}
	}
	return evaluateBoundPlacement(txn, target, nodeName)
}

// evaluateBoundPlacement assumes target is already present in state and bound
// to nodeName. It is the single source of truth for both Filter and
// preemption feasibility.
func evaluateBoundPlacement(state stateView, target *Pod, nodeName string) []string {
	node, ok := state.viewNode(nodeName)
	if !ok {
		return []string{fmt.Sprintf("node %q does not exist", nodeName)}
	}

	reasons := make([]string, 0)
	if node.Unschedulable {
		reasons = append(reasons, "node is unschedulable")
	}
	if reason := nodeSelectorFailure(target, node); reason != "" {
		reasons = append(reasons, reason)
	}
	if reason := nodeAffinityFailure(target, node); reason != "" {
		reasons = append(reasons, reason)
	}
	if reason := taintFailure(target, node); reason != "" {
		reasons = append(reasons, reason)
	}
	reasons = append(reasons, resourceFailures(state, nodeName)...)
	reasons = append(reasons, targetAffinityFailures(state, target)...)
	reasons = append(reasons, hardPodAffinityFailures(state)...)
	reasons = append(reasons, hardPodAntiAffinityFailures(state)...)
	reasons = append(reasons, topologySpreadFailures(state, target)...)
	return uniqueSorted(reasons)
}

func nodeSelectorFailure(pod *Pod, node *Node) string {
	for key, want := range pod.NodeSelector {
		got, exists := node.Labels[key]
		if !exists || got != want {
			return fmt.Sprintf("node selector %s=%s is not satisfied", key, want)
		}
	}
	return ""
}

func nodeAffinityFailure(pod *Pod, node *Node) string {
	if pod.Affinity == nil || pod.Affinity.NodeAffinity == nil {
		return ""
	}
	required := pod.Affinity.NodeAffinity.Required
	if len(required) == 0 {
		return ""
	}
	for _, term := range required {
		if term.Matches(node.Labels) {
			return ""
		}
	}
	return "required node affinity is not satisfied"
}

func taintFailure(pod *Pod, node *Node) string {
	for _, taint := range node.Taints {
		if taint.Effect != TaintEffectNoSchedule && taint.Effect != TaintEffectNoExecute {
			continue
		}
		if !pod.ToleratesTaint(taint) {
			return fmt.Sprintf("taint %s=%s:%s is not tolerated", taint.Key, taint.Value, taint.Effect)
		}
	}
	return ""
}

func resourceFailures(state stateView, nodeName string) []string {
	node, ok := state.viewNode(nodeName)
	if !ok {
		return []string{fmt.Sprintf("node %q does not exist", nodeName)}
	}
	used := make(Resources)
	for _, pod := range state.viewPodsOnNode(nodeName) {
		used = used.Add(pod.Requests)
	}
	reasons := make([]string, 0)
	for name, needed := range used {
		if needed <= 0 {
			continue
		}
		if needed > node.Allocatable[name] {
			reasons = append(reasons, fmt.Sprintf("insufficient %s: requested %d, allocatable %d", name, needed, node.Allocatable[name]))
		}
	}
	sort.Strings(reasons)
	return reasons
}

func targetAffinityFailures(state stateView, target *Pod) []string {
	if target.Affinity == nil {
		return nil
	}
	reasons := make([]string, 0)
	if target.Affinity.PodAffinity != nil {
		for i, term := range target.Affinity.PodAffinity.Required {
			if !termSatisfied(state, target, target.Namespace, term) {
				reasons = append(reasons, fmt.Sprintf("required pod affinity term %d is not satisfied", i))
			}
		}
	}
	if target.Affinity.PodAntiAffinity != nil {
		for i, term := range target.Affinity.PodAntiAffinity.Required {
			if termHasMatchingPod(state, target, target.Namespace, term) {
				reasons = append(reasons, fmt.Sprintf("required pod anti-affinity term %d conflicts", i))
			}
		}
	}
	return reasons
}

func termSatisfied(state stateView, owner *Pod, ownerNamespace string, term PodAffinityTerm) bool {
	if term.TopologyKey == "" {
		return false
	}
	ownerDomain, ok := podDomain(state, owner, term.TopologyKey)
	if !ok {
		return false
	}
	for _, candidate := range boundPods(state) {
		if candidate.Key() == owner.Key() {
			continue
		}
		if !termMatchesPod(state, ownerNamespace, term, candidate) {
			continue
		}
		domain, ok := podDomain(state, candidate, term.TopologyKey)
		if ok && domain == ownerDomain {
			return true
		}
	}
	return false
}

func termHasMatchingPod(state stateView, owner *Pod, ownerNamespace string, term PodAffinityTerm) bool {
	if term.TopologyKey == "" {
		return false
	}
	ownerDomain, ok := podDomain(state, owner, term.TopologyKey)
	if !ok {
		return false
	}
	for _, candidate := range boundPods(state) {
		if candidate.Key() == owner.Key() {
			continue
		}
		if !termMatchesPod(state, ownerNamespace, term, candidate) {
			continue
		}
		domain, ok := podDomain(state, candidate, term.TopologyKey)
		if ok && domain == ownerDomain {
			return true
		}
	}
	return false
}

func termMatchesPod(state stateView, ownerNamespace string, term PodAffinityTerm, candidate *Pod) bool {
	if candidate == nil || candidate.NodeName == "" {
		return false
	}
	if !termNamespaceMatches(state, ownerNamespace, term, candidate.Namespace) {
		return false
	}
	return term.LabelSelector.Matches(candidate.Labels)
}

func termNamespaceMatches(state stateView, ownerNamespace string, term PodAffinityTerm, candidateNamespace string) bool {
	if len(term.Namespaces) == 0 && term.NamespaceSelector == nil {
		return ownerNamespace == candidateNamespace
	}
	if containsString(term.Namespaces, candidateNamespace) {
		return true
	}
	if term.NamespaceSelector != nil {
		return term.NamespaceSelector.Matches(state.viewNamespaceLabels(candidateNamespace))
	}
	return false
}

func podDomain(state stateView, pod *Pod, topologyKey string) (string, bool) {
	if pod == nil || pod.NodeName == "" || topologyKey == "" {
		return "", false
	}
	node, ok := state.viewNode(pod.NodeName)
	if !ok {
		return "", false
	}
	domain, ok := node.Labels[topologyKey]
	return domain, ok && domain != ""
}

func boundPods(state stateView) []*Pod {
	pods := state.viewAllPods()
	out := make([]*Pod, 0, len(pods))
	for _, pod := range pods {
		if pod.NodeName != "" {
			out = append(out, pod)
		}
	}
	return out
}

func hardPodAffinityFailures(state stateView) []string {
	reasons := make([]string, 0)
	for _, pod := range boundPods(state) {
		if pod.Affinity == nil || pod.Affinity.PodAffinity == nil {
			continue
		}
		for i, term := range pod.Affinity.PodAffinity.Required {
			if !termSatisfied(state, pod, pod.Namespace, term) {
				reasons = append(reasons, fmt.Sprintf("pod %s required affinity term %d is unsatisfied", pod.Key(), i))
			}
		}
	}
	return reasons
}

func hardPodAntiAffinityFailures(state stateView) []string {
	reasons := make([]string, 0)
	for _, pod := range boundPods(state) {
		if pod.Affinity == nil || pod.Affinity.PodAntiAffinity == nil {
			continue
		}
		for i, term := range pod.Affinity.PodAntiAffinity.Required {
			if termHasMatchingPod(state, pod, pod.Namespace, term) {
				reasons = append(reasons, fmt.Sprintf("pod %s required anti-affinity term %d conflicts", pod.Key(), i))
			}
		}
	}
	return reasons
}

func topologySpreadFailures(state stateView, target *Pod) []string {
	reasons := make([]string, 0)
	for i, constraint := range target.TopologySpreadConstraints {
		action := constraint.WhenUnsatisfiable
		if action == "" {
			action = DoNotSchedule
		}
		if action != DoNotSchedule {
			continue
		}
		if constraint.MaxSkew < 0 {
			reasons = append(reasons, fmt.Sprintf("topology spread constraint %d has negative maxSkew", i))
			continue
		}
		if constraint.TopologyKey == "" {
			reasons = append(reasons, fmt.Sprintf("topology spread constraint %d has an empty topology key", i))
			continue
		}
		counts, domains := topologyCounts(state, constraint.TopologyKey, constraint.LabelSelector)
		domain, ok := podDomain(state, target, constraint.TopologyKey)
		if !ok {
			reasons = append(reasons, fmt.Sprintf("topology spread constraint %d: node lacks topology key %s", i, constraint.TopologyKey))
			continue
		}
		if _, exists := counts[domain]; !exists {
			counts[domain] = 0
			domains = append(domains, domain)
			sort.Strings(domains)
		}
		minDomains := constraint.MinDomains
		if minDomains <= 0 {
			minDomains = 1
		}
		minimum := 0
		if len(domains) >= minDomains {
			minimum = -1
			for _, item := range domains {
				if minimum < 0 || counts[item] < minimum {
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
		if maximum-minimum > constraint.MaxSkew {
			reasons = append(reasons, fmt.Sprintf(
				"topology spread constraint %d violated: skew %d exceeds maxSkew %d",
				i, maximum-minimum, constraint.MaxSkew,
			))
		}
	}
	return reasons
}

func topologyCounts(state stateView, topologyKey string, selector LabelSelector) (map[string]int, []string) {
	return topologyCountsExcluding(state, topologyKey, selector, "")
}

func topologyCountsExcluding(state stateView, topologyKey string, selector LabelSelector, excludePodKey string) (map[string]int, []string) {
	counts := make(map[string]int)
	domains := make([]string, 0)
	for _, nodeName := range state.viewNodeNames() {
		node, ok := state.viewNode(nodeName)
		if !ok {
			continue
		}
		domain, ok := node.Labels[topologyKey]
		if !ok || domain == "" {
			continue
		}
		if _, seen := counts[domain]; !seen {
			counts[domain] = 0
			domains = append(domains, domain)
		}
	}
	for _, pod := range boundPods(state) {
		if excludePodKey != "" && pod.Key() == excludePodKey {
			continue
		}
		if !selector.Matches(pod.Labels) {
			continue
		}
		node, ok := state.viewNode(pod.NodeName)
		if !ok {
			continue
		}
		domain, ok := node.Labels[topologyKey]
		if !ok || domain == "" {
			continue
		}
		counts[domain]++
	}
	sort.Strings(domains)
	return counts, domains
}

func uniqueSorted(values []string) []string {
	if len(values) == 0 {
		return nil
	}
	sort.Strings(values)
	out := values[:0]
	for _, value := range values {
		if len(out) == 0 || out[len(out)-1] != value {
			out = append(out, value)
		}
	}
	return out
}
