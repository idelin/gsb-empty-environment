package affinity

import (
	"errors"
	"fmt"
)

// MaxScore is the upper bound of the normalized score range.
const MaxScore = 100

// Scheduler evaluates affinity rules against a Cluster snapshot. It is safe
// for concurrent use only if the underlying Cluster is not mutated while
// calls are in flight.
type Scheduler struct {
	cluster *Cluster
}

// NewScheduler creates a Scheduler backed by cluster.
func NewScheduler(cluster *Cluster) *Scheduler {
	if cluster == nil {
		cluster = &Cluster{}
	}
	return &Scheduler{cluster: cluster}
}

// Cluster returns the backing cluster snapshot.
func (s *Scheduler) Cluster() *Cluster {
	return s.cluster
}

// Placement is the result of scheduling one pod.
type Placement struct {
	// PodName is the placed pod's name.
	PodName string
	// Namespace is the placed pod's namespace.
	Namespace string
	// Node is the chosen node.
	Node string
	// Score is the normalized 0..100 score of the chosen node among feasible nodes.
	Score int
	// RawScore is the unnormalized weighted sum for the chosen node.
	RawScore int
}

// Plan is the result of a sequential batch placement.
type Plan struct {
	Placements []Placement
}

// NoFeasibleNodeError describes a pod for which every candidate node failed
// the hard filters.
type NoFeasibleNodeError struct {
	Pod        string
	Rejections []Rejection
}

// Error implements error.
func (e *NoFeasibleNodeError) Error() string {
	if e == nil {
		return "affinity: no feasible node"
	}
	return fmt.Sprintf("affinity: no feasible node for pod %s (%d rejection(s))", e.Pod, len(e.Rejections))
}

var errNilPod = errors.New("affinity: pod must not be nil")

// Schedule runs the full filter chain for every node and then scores the
// feasible nodes. The highest normalized score wins; ties are broken by the
// node's order in Cluster.Nodes, which makes placement deterministic.
func (s *Scheduler) Schedule(pod *Pod) (*Placement, error) {
	if pod == nil {
		return nil, errNilPod
	}
	normalizePodNamespace(pod)

	var feasible []string
	var rejections []Rejection
	for _, node := range s.cluster.Nodes {
		result := s.Filter(pod, node.Name)
		if result.Eligible {
			feasible = append(feasible, node.Name)
		} else {
			rejections = append(rejections, result.Rejections...)
		}
	}
	if len(feasible) == 0 {
		return nil, &NoFeasibleNodeError{Pod: pod.Key(), Rejections: rejections}
	}

	raw := make(map[string]int, len(feasible))
	for _, nodeName := range feasible {
		raw[nodeName] = s.RawScore(pod, nodeName)
	}
	normalized := NormalizeScores(raw)

	best := feasible[0]
	bestScore := normalized[best]
	for _, nodeName := range feasible[1:] {
		if score := normalized[nodeName]; score > bestScore {
			best = nodeName
			bestScore = score
		}
	}
	return &Placement{
		PodName:   pod.Name,
		Namespace: pod.Namespace,
		Node:      best,
		Score:     bestScore,
		RawScore:  raw[best],
	}, nil
}

// PlaceAll schedules pods one by one against the cluster. Each successful
// placement is recorded as a running pod bound to its node before the next
// pod is evaluated, so later pods see earlier placements in both filtering
// and scoring. A failure stops the batch and returns the partial plan.
func (s *Scheduler) PlaceAll(pods []Pod) (*Plan, error) {
	plan := &Plan{}
	for index := range pods {
		pod := pods[index]
		normalizePodNamespace(&pod)
		placement, err := s.Schedule(&pod)
		if err != nil {
			return plan, fmt.Errorf("affinity: batch placement index %d (%s): %w", index, pod.Key(), err)
		}
		placed := pod
		placed.Node = placement.Node
		if placed.Phase == "" {
			placed.Phase = PodPhaseRunning
		}
		s.cluster.AddPod(placed)
		plan.Placements = append(plan.Placements, *placement)
	}
	return plan, nil
}

// PlaceAll is a convenience wrapper around NewScheduler(cluster).PlaceAll.
func PlaceAll(cluster *Cluster, pods []Pod) (*Plan, error) {
	return NewScheduler(cluster).PlaceAll(pods)
}

// VerifyPlacement is a convenience wrapper around NewScheduler(cluster).Verify.
func VerifyPlacement(cluster *Cluster) []Violation {
	return NewScheduler(cluster).Verify()
}

func normalizePodNamespace(pod *Pod) {
	if pod != nil && pod.Namespace == "" {
		pod.Namespace = DefaultNamespace
	}
}
