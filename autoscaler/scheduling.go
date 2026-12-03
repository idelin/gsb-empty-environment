package autoscaler

import (
	"encoding/json"
	"fmt"
	"sort"
	"strings"
)

// UnschedulablePod explains why a pod could not be placed.
type UnschedulablePod struct {
	Name      string
	Namespace string
	Reason    string
}

func (u UnschedulablePod) String() string {
	if u.Namespace != "" {
		return u.Namespace + "/" + u.Name + ": " + u.Reason
	}
	return u.Name + ": " + u.Reason
}

type schedulingNode struct {
	node    Node
	alloc   Resources
	used    Resources
	maxPods int
	pods    []Pod
	target  bool
}

func newSchedulingNode(n Node, target bool) *schedulingNode {
	alloc := nodeResources(n)
	maxPods := n.MaxPods
	return &schedulingNode{node: n, alloc: alloc, maxPods: maxPods, target: target}
}

func (n *schedulingNode) remaining() Resources {
	return n.alloc.Sub(n.used)
}

func (n *schedulingNode) addPod(p Pod) {
	n.used = n.used.Add(p.Requests)
	n.pods = append(n.pods, p)
}

func (n *schedulingNode) addFixedPod(p Pod) {
	n.used = n.used.Add(p.Requests)
	n.pods = append(n.pods, p)
}

func (n *schedulingNode) podCapacityLeft() int {
	if n.maxPods <= 0 {
		return int(^uint(0) >> 1)
	}
	return n.maxPods - len(n.pods)
}

type placementPolicy int

const (
	policyBestFit placementPolicy = iota
	policyFirstFit
)

type placementResult struct {
	assignments map[string]string
	placed      map[string]bool
	unplaced    []UnschedulablePod
	placedCount int
}

func newPlacementResult() placementResult {
	return placementResult{
		assignments: make(map[string]string),
		placed:      make(map[string]bool),
	}
}

// placePods places pods into the provided scheduling nodes. Nodes marked
// !target are context-only: they participate in topology and affinity checks
// but cannot receive a new pod.
func placePods(pods []Pod, nodes []*schedulingNode, policy placementPolicy) placementResult {
	result := newPlacementResult()
	if len(pods) == 0 {
		return result
	}
	classes := groupPodClasses(pods)
	// Largest classes first is the classic first-fit-decreasing heuristic and
	// also makes the class fast path visit large objects before small ones.
	sort.SliceStable(classes, func(i, j int) bool {
		di, dj := classes[i].pods[0].Requests, classes[j].pods[0].Requests
		if di.CPU != dj.CPU {
			return di.CPU > dj.CPU
		}
		if di.Memory != dj.Memory {
			return di.Memory > dj.Memory
		}
		if di.GPU != dj.GPU {
			return di.GPU > dj.GPU
		}
		if di.Storage != dj.Storage {
			return di.Storage > dj.Storage
		}
		return classes[i].key < classes[j].key
	})
	for _, class := range classes {
		if class.simple {
			placeSimpleClass(class.pods, nodes, policy, &result)
			continue
		}
		for _, pod := range class.pods {
			if placeOnePod(pod, nodes, policy, &result) {
				result.placedCount++
			}
		}
	}
	if len(result.unplaced) > 0 && exactSearchApplies(pods, nodes) {
		if exact, ok := exactPlacePods(pods, nodes); ok {
			return exact
		}
	}
	return result
}

func exactSearchApplies(pods []Pod, nodes []*schedulingNode) bool {
	if len(pods) > 18 {
		return false
	}
	targets := 0
	for _, node := range nodes {
		if node.target {
			targets++
		}
	}
	return targets > 0 && targets <= 8
}

type exactState struct {
	nodes  []*schedulingNode
	pods   []Pod
	result placementResult
	steps  int
	limit  int
}

func exactPlacePods(pods []Pod, nodes []*schedulingNode) (placementResult, bool) {
	clones := make([]*schedulingNode, 0, len(nodes))
	for _, node := range nodes {
		clone := *node
		clone.pods = append([]Pod(nil), node.pods...)
		clones = append(clones, &clone)
	}
	ordered := append([]Pod(nil), pods...)
	sort.SliceStable(ordered, func(i, j int) bool {
		a, b := ordered[i].Requests, ordered[j].Requests
		if a.CPU != b.CPU {
			return a.CPU > b.CPU
		}
		if a.Memory != b.Memory {
			return a.Memory > b.Memory
		}
		if a.GPU != b.GPU {
			return a.GPU > b.GPU
		}
		if a.Storage != b.Storage {
			return a.Storage > b.Storage
		}
		return ordered[i].Name < ordered[j].Name
	})
	state := &exactState{
		nodes:  clones,
		pods:   ordered,
		result: newPlacementResult(),
		limit:  250000,
	}
	if !state.enoughCapacity(0) {
		return placementResult{}, false
	}
	if state.search(0) {
		state.result.placedCount = len(ordered)
		return state.result, true
	}
	return placementResult{}, false
}

func (s *exactState) enoughCapacity(index int) bool {
	var demand Resources
	podSlots := 0
	for i := index; i < len(s.pods); i++ {
		demand = demand.Add(s.pods[i].Requests)
		podSlots++
	}
	var available Resources
	slots := 0
	for _, node := range s.nodes {
		if !node.target {
			continue
		}
		available = available.Add(node.remaining())
		if node.maxPods <= 0 {
			slots = len(s.pods)
		} else {
			slots += node.podCapacityLeft()
		}
	}
	return demand.Fits(available) && podSlots <= slots
}

func (s *exactState) search(index int) bool {
	if s.steps > s.limit {
		return false
	}
	s.steps++
	if index >= len(s.pods) {
		return true
	}
	if !s.enoughCapacity(index) {
		return false
	}
	pod := s.pods[index]
	candidates := make([]*schedulingNode, 0, len(s.nodes))
	for _, node := range s.nodes {
		if !node.target {
			continue
		}
		if ok, _ := podFitsSchedulingNode(pod, node, s.nodes); ok {
			candidates = append(candidates, node)
		}
	}
	sort.SliceStable(candidates, func(i, j int) bool {
		return placementRemainderScore(candidates[i], pod) < placementRemainderScore(candidates[j], pod)
	})
	for _, node := range candidates {
		oldUsed := node.used
		oldLen := len(node.pods)
		node.addPod(pod)
		key := podKey(pod)
		s.result.assignments[key] = node.node.Name
		s.result.placed[key] = true
		if s.search(index + 1) {
			return true
		}
		delete(s.result.assignments, key)
		delete(s.result.placed, key)
		node.used = oldUsed
		node.pods = node.pods[:oldLen]
		if s.steps > s.limit {
			return false
		}
	}
	return false
}

type podClass struct {
	key    string
	pods   []Pod
	simple bool
}

func groupPodClasses(pods []Pod) []*podClass {
	byKey := make(map[string]*podClass)
	order := make([]string, 0)
	for _, p := range pods {
		key := podSignature(p)
		class, ok := byKey[key]
		if !ok {
			class = &podClass{key: key, simple: podCanUseSimplePath(p)}
			byKey[key] = class
			order = append(order, key)
		}
		class.pods = append(class.pods, p)
	}
	classes := make([]*podClass, 0, len(order))
	for _, key := range order {
		classes = append(classes, byKey[key])
	}
	return classes
}

type podSignatureJSON struct {
	Requests           Resources
	NodeSelector       map[string]string
	Tolerations        []Toleration
	NodeAffinity       *NodeAffinity
	PodAffinity        []PodAffinityTerm
	PodAntiAffinity    []PodAffinityTerm
	TopologySpread     []TopologySpreadConstraint
	VolumeNodeAffinity *NodeAffinity
	VolumeZones        []string
	Labels             map[string]string
	Namespace          string
	Priority           int32
}

func podSignature(p Pod) string {
	payload := podSignatureJSON{
		Requests:           p.Requests,
		NodeSelector:       p.NodeSelector,
		Tolerations:        p.Tolerations,
		NodeAffinity:       requiredNodeAffinity(p),
		PodAffinity:        podAffinityTerms(p),
		PodAntiAffinity:    podAntiAffinityTerms(p),
		TopologySpread:     p.TopologySpread,
		VolumeNodeAffinity: p.VolumeNodeAffinity,
		VolumeZones:        p.VolumeZones,
		Labels:             p.Labels,
		Namespace:          p.Namespace,
		Priority:           p.Priority,
	}
	data, err := json.Marshal(payload)
	if err != nil {
		return fmt.Sprintf("%#v", payload)
	}
	return string(data)
}

func podCanUseSimplePath(p Pod) bool {
	if len(podAffinityTerms(p)) > 0 || len(podAntiAffinityTerms(p)) > 0 {
		return false
	}
	for _, c := range p.TopologySpread {
		if spreadWhenUnsatisfiable(c.WhenUnsatisfiable) == "DoNotSchedule" {
			return false
		}
	}
	return true
}

func placeSimpleClass(pods []Pod, nodes []*schedulingNode, policy placementPolicy, result *placementResult) {
	// Compatibility is independent of current load for the class. Evaluate it
	// once per node instead of once per pod.
	compatible := make([]*schedulingNode, 0, len(nodes))
	for _, node := range nodes {
		if !node.target {
			continue
		}
		ok, _ := podMatchesNodeBase(pods[0], node.node, node.node.Taints)
		if ok {
			compatible = append(compatible, node)
		}
	}
	remainingPods := pods
	for len(remainingPods) > 0 {
		var chosen *schedulingNode
		var chosenFit int
		for _, node := range compatible {
			k := nodeReplicasFit(node, remainingPods[0])
			if k <= 0 {
				continue
			}
			if chosen == nil || betterPlacement(node, chosen, remainingPods[0], policy) {
				chosen = node
				chosenFit = k
			}
		}
		if chosen == nil {
			for _, pod := range remainingPods {
				addUnplaced(pod, "no node satisfies resources, selectors, and taints", result)
			}
			return
		}
		if chosenFit > len(remainingPods) {
			chosenFit = len(remainingPods)
		}
		for i := 0; i < chosenFit; i++ {
			pod := remainingPods[i]
			chosen.addPod(pod)
			result.assignments[podKey(pod)] = chosen.node.Name
			result.placed[podKey(pod)] = true
			result.placedCount++
		}
		remainingPods = remainingPods[chosenFit:]
	}
}

func nodeReplicasFit(n *schedulingNode, p Pod) int {
	ok, _ := podMatchesNodeBase(p, n.node, n.node.Taints)
	if !ok {
		return 0
	}
	rem := n.remaining()
	k := int(^uint(0) >> 1)
	allZero := true
	for _, pair := range [][2]int64{
		{p.Requests.CPU, rem.CPU},
		{p.Requests.Memory, rem.Memory},
		{p.Requests.GPU, rem.GPU},
		{p.Requests.Storage, rem.Storage},
	} {
		request, available := pair[0], pair[1]
		if request <= 0 {
			continue
		}
		allZero = false
		if available < request {
			return 0
		}
		k = minInt(k, int(available/request))
	}
	if allZero {
		// All-zero resource requests still consume pod slots; fill the node.
		k = n.podCapacityLeft()
	}
	if capLeft := n.podCapacityLeft(); capLeft < k {
		k = capLeft
	}
	return k
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}

func placeOnePod(pod Pod, nodes []*schedulingNode, policy placementPolicy, result *placementResult) bool {
	var chosen *schedulingNode
	for _, node := range nodes {
		if !node.target {
			continue
		}
		ok, reason := podFitsSchedulingNode(pod, node, nodes)
		if !ok {
			_ = reason
			continue
		}
		if chosen == nil || (node.target && betterPlacement(node, chosen, pod, policy)) {
			chosen = node
		}
	}
	if chosen == nil {
		reason := "no node satisfies resources, selectors, and taints"
		for _, node := range nodes {
			if !node.target {
				continue
			}
			if ok, why := podFitsSchedulingNode(pod, node, nodes); !ok {
				reason = why
				break
			}
		}
		addUnplaced(pod, reason, result)
		return false
	}
	chosen.addPod(pod)
	result.assignments[podKey(pod)] = chosen.node.Name
	result.placed[podKey(pod)] = true
	return true
}

func addUnplaced(p Pod, reason string, result *placementResult) {
	result.unplaced = append(result.unplaced, UnschedulablePod{Name: p.Name, Namespace: p.Namespace, Reason: reason})
}

func betterPlacement(candidate, current *schedulingNode, p Pod, policy placementPolicy) bool {
	if policy == policyFirstFit {
		return false
	}
	// Best fit leaves the smallest normalized remainder after the pod.
	candidateScore := placementRemainderScore(candidate, p)
	currentScore := placementRemainderScore(current, p)
	if candidateScore != currentScore {
		return candidateScore < currentScore
	}
	return candidate.node.Name < current.node.Name
}

func placementRemainderScore(n *schedulingNode, p Pod) float64 {
	rem := n.remaining().Sub(p.Requests)
	score := 0.0
	weight := 0.0
	for _, pair := range [][3]int64{
		{rem.CPU, n.alloc.CPU, 1},
		{rem.Memory, n.alloc.Memory, 1},
		{rem.GPU, n.alloc.GPU, 1},
		{rem.Storage, n.alloc.Storage, 1},
	} {
		if pair[1] <= 0 {
			continue
		}
		score += float64(pair[0]) / float64(pair[1])
		weight += float64(pair[2])
	}
	if weight == 0 {
		return 0
	}
	return score / weight
}

func podFitsSchedulingNode(p Pod, node *schedulingNode, all []*schedulingNode) (bool, string) {
	if !node.target {
		return false, "node is not a placement target"
	}
	if ok, reason := podMatchesNodeBase(p, node.node, node.node.Taints); !ok {
		return false, reason
	}
	if !(node.used.Add(p.Requests)).Fits(node.alloc) {
		return false, "insufficient node resources"
	}
	if node.podCapacityLeft() <= 0 {
		return false, "node pod capacity exhausted"
	}
	if ok, reason := podAffinityRulesOK(p, node.node, all); !ok {
		return false, reason
	}
	if ok, reason := podAntiAffinityRulesOK(p, node.node, all); !ok {
		return false, reason
	}
	if ok, reason := topologySpreadOK(p, node.node, all); !ok {
		return false, reason
	}
	return true, ""
}

func podAffinityRulesOK(p Pod, candidate Node, nodes []*schedulingNode) (bool, string) {
	for _, term := range podAffinityTerms(p) {
		if !hasMatchingPodInDomain(p, term, candidate, nodes) {
			return false, "required pod affinity is not satisfied"
		}
	}
	return true, ""
}

func podAntiAffinityRulesOK(p Pod, candidate Node, nodes []*schedulingNode) (bool, string) {
	for _, term := range podAntiAffinityTerms(p) {
		if topologyKeyMatchesPod(term, p, candidate, nodes) {
			return false, "required pod anti-affinity would be violated"
		}
	}
	return true, ""
}

func hasMatchingPodInDomain(p Pod, term PodAffinityTerm, candidate Node, nodes []*schedulingNode) bool {
	for _, other := range nodes {
		if !sameNodeDomain(candidate, other.node, term.TopologyKey) {
			continue
		}
		for _, placed := range other.pods {
			if !termNamespaceMatches(term, p, placed) {
				continue
			}
			if matchLabelSelector(term.LabelSelector, placed.Labels) {
				return true
			}
		}
	}
	return false
}

func topologyKeyMatchesPod(term PodAffinityTerm, p Pod, candidate Node, nodes []*schedulingNode) bool {
	for _, other := range nodes {
		if !sameNodeDomain(candidate, other.node, term.TopologyKey) {
			continue
		}
		for _, placed := range other.pods {
			if !termNamespaceMatches(term, p, placed) {
				continue
			}
			if matchLabelSelector(term.LabelSelector, placed.Labels) {
				return true
			}
		}
	}
	return false
}

func sameNodeDomain(a, b Node, topologyKey string) bool {
	if topologyKey == "" {
		return a.Name == b.Name
	}
	av, aok := domainValue(a, topologyKey)
	bv, bok := domainValue(b, topologyKey)
	return aok && bok && av == bv
}

func domainValue(n Node, topologyKey string) (string, bool) {
	if value, ok := n.Labels[topologyKey]; ok && value != "" {
		return value, true
	}
	if topologyKey == "kubernetes.io/hostname" || topologyKey == "topology.kubernetes.io/hostname" {
		if n.Name != "" {
			return n.Name, true
		}
	}
	if strings.Contains(strings.ToLower(topologyKey), "zone") && n.Zone != "" {
		return n.Zone, true
	}
	return "", false
}

func termNamespaceMatches(term PodAffinityTerm, p, other Pod) bool {
	if len(term.Namespaces) == 0 {
		return p.Namespace == other.Namespace || p.Namespace == ""
	}
	for _, ns := range term.Namespaces {
		if ns == other.Namespace {
			return true
		}
	}
	return false
}

func topologySpreadOK(p Pod, candidate Node, nodes []*schedulingNode) (bool, string) {
	for _, constraint := range p.TopologySpread {
		if spreadWhenUnsatisfiable(constraint.WhenUnsatisfiable) != "DoNotSchedule" {
			continue
		}
		if constraint.TopologyKey == "" {
			continue
		}
		candidateDomain, ok := domainValue(candidate, constraint.TopologyKey)
		if !ok {
			return false, "topology spread key is missing on node"
		}
		counts := map[string]int{}
		for _, node := range nodes {
			domain, exists := domainValue(node.node, constraint.TopologyKey)
			if !exists {
				continue
			}
			if _, seen := counts[domain]; !seen {
				counts[domain] = 0
			}
			for _, placed := range node.pods {
				if matchLabelSelector(constraint.LabelSelector, placed.Labels) {
					counts[domain]++
				}
			}
		}
		if _, exists := counts[candidateDomain]; !exists {
			counts[candidateDomain] = 0
		}
		if constraint.MinDomains > 0 && int32(len(counts)) < constraint.MinDomains {
			return false, "topology spread minDomains is not met"
		}
		// The candidate pod itself counts in its domain if it matches.
		if matchLabelSelector(constraint.LabelSelector, p.Labels) {
			counts[candidateDomain]++
		}
		minCount := int(^uint(0) >> 1)
		maxCount := 0
		for _, count := range counts {
			if count < minCount {
				minCount = count
			}
			if count > maxCount {
				maxCount = count
			}
		}
		maxSkew := int(constraint.MaxSkew)
		if maxSkew <= 0 {
			maxSkew = 1
		}
		if maxCount-minCount > maxSkew {
			return false, "required topology spread constraint would be violated"
		}
	}
	return true, ""
}

func initSchedulingNode(n Node, extraPods []Pod, target bool) *schedulingNode {
	sn := newSchedulingNode(n, target)
	for _, p := range n.Pods {
		sn.addFixedPod(p)
	}
	for _, p := range extraPods {
		sn.addFixedPod(p)
	}
	return sn
}

func lowerBoundNodes(pods []Pod, capacity Resources, maxPods int) int {
	if len(pods) == 0 {
		return 0
	}
	var total Resources
	for _, p := range pods {
		total = total.Add(p.Requests)
	}
	lower := 0
	impossible := false
	dims := [][2]int64{
		{total.CPU, capacity.CPU},
		{total.Memory, capacity.Memory},
		{total.GPU, capacity.GPU},
		{total.Storage, capacity.Storage},
	}
	for _, pair := range dims {
		sum, cap := pair[0], pair[1]
		if sum <= 0 {
			continue
		}
		if cap <= 0 {
			impossible = true
			break
		}
		n := int(ceilDiv(sum, cap))
		if n > lower {
			lower = n
		}
	}
	if impossible {
		return -1
	}
	if maxPods > 0 {
		n := int(ceilDiv(int64(len(pods)), int64(maxPods)))
		if n > lower {
			lower = n
		}
	}
	// Pods that require hostname-level anti-affinity with a selector matching
	// themselves can never share a node.
	for _, class := range groupPodClasses(pods) {
		perNode := int(ceilDiv(int64(len(class.pods)), int64(maxSelfReplicasPerNode(class.pods[0], capacity))))
		if perNode > lower {
			lower = perNode
		}
	}
	if lower < 1 {
		lower = 1
	}
	return lower
}

func maxSelfReplicasPerNode(p Pod, capacity Resources) int {
	limit := int(^uint(0) >> 1)
	for _, term := range podAntiAffinityTerms(p) {
		if term.TopologyKey != "kubernetes.io/hostname" && term.TopologyKey != "topology.kubernetes.io/hostname" {
			continue
		}
		if !matchLabelSelector(term.LabelSelector, p.Labels) {
			continue
		}
		return 1
	}
	for _, pair := range [][2]int64{
		{p.Requests.CPU, capacity.CPU},
		{p.Requests.Memory, capacity.Memory},
		{p.Requests.GPU, capacity.GPU},
		{p.Requests.Storage, capacity.Storage},
	} {
		request, cap := pair[0], pair[1]
		if request <= 0 || cap <= 0 {
			continue
		}
		limit = minInt(limit, int(cap/request))
	}
	if limit == int(^uint(0)>>1) {
		limit = 1
	}
	if limit < 1 {
		limit = 1
	}
	return limit
}
