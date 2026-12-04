package preemption

import "time"

type PreemptionPolicy string

const (
	PolicyPreemptLowerPriority PreemptionPolicy = "PreemptLowerPriority"
	PolicyNever                PreemptionPolicy = "Never"
)

func (policy PreemptionPolicy) AllowsPreemption() bool {
	return policy != PolicyNever
}

const (
	ResourceCPU    = "cpu"
	ResourceMemory = "memory"
)

type ResourceList map[string]int64

func CPUResources(millicores int64) ResourceList {
	return ResourceList{ResourceCPU: millicores}
}

func MemoryResources(bytes int64) ResourceList {
	return ResourceList{ResourceMemory: bytes}
}

func ExtendedResource(name string, amount int64) ResourceList {
	return ResourceList{name: amount}
}

func (resources ResourceList) Clone() ResourceList {
	if resources == nil {
		return ResourceList{}
	}
	clone := make(ResourceList, len(resources))
	for name, amount := range resources {
		clone[name] = amount
	}
	return clone
}

func AddResources(destination ResourceList, source ResourceList) {
	for name, amount := range source {
		destination[name] += amount
	}
}

func SumResources(pods []*Pod) ResourceList {
	used := ResourceList{}
	for _, pod := range pods {
		if pod != nil {
			AddResources(used, pod.Requests)
		}
	}
	return used
}

func ResourcesFit(used ResourceList, limit ResourceList) bool {
	for name, required := range used {
		if required > limit[name] {
			return false
		}
	}
	return true
}

type LabelSelector map[string]string

func (selector LabelSelector) Matches(labels map[string]string) bool {
	for key, expected := range selector {
		if labels[key] != expected {
			return false
		}
	}
	return true
}

type AffinityTerm struct {
	Selector    LabelSelector
	TopologyKey string
}

type Affinity struct {
	NodeSelector            map[string]string
	RequiredNodeAffinity    []LabelSelector
	RequiredPodAffinity     []AffinityTerm
	RequiredPodAntiAffinity []AffinityTerm
}

type Pod struct {
	UID               string
	Name              string
	Priority          int32
	PreemptionPolicy  PreemptionPolicy
	CreatedAt         time.Time
	Labels            map[string]string
	Requests          ResourceList
	Affinity          Affinity
	NominatedNodeName string
}

type Node struct {
	Name          string
	Labels        map[string]string
	Capacity      ResourceList
	Allocatable   ResourceList
	Pods          []*Pod
	NominatedPods []*Pod
}

func (node *Node) ResourceLimit() ResourceList {
	if len(node.Allocatable) > 0 {
		return node.Allocatable
	}
	return node.Capacity
}

type PDB struct {
	Name             string
	Selector         LabelSelector
	MinAvailable     int
	MaxUnavailable   *int
	HealthyReplicas  int
	ExpectedReplicas int
}

func NewPDB(name string, selector map[string]string, allowedDisruptions int) *PDB {
	return &PDB{
		Name:           name,
		Selector:       LabelSelector(selector),
		MaxUnavailable: IntPtr(allowedDisruptions),
	}
}

func IntPtr(value int) *int {
	return &value
}

func (pdb *PDB) AllowedDisruptions(selectedPods int) int {
	if pdb.MaxUnavailable != nil {
		if *pdb.MaxUnavailable < 0 {
			return 0
		}
		return *pdb.MaxUnavailable
	}
	healthy := pdb.HealthyReplicas
	if healthy <= 0 {
		healthy = selectedPods
	}
	allowed := healthy - pdb.MinAvailable
	if allowed < 0 {
		return 0
	}
	return allowed
}

type PlacementFilter func(node *Node, survivingPods []*Pod, preemptor *Pod) bool

type Request struct {
	Preemptor     *Pod
	Nodes         []*Node
	PDBs          []*PDB
	NominatedPods []*Pod
	Filters       []PlacementFilter
}

type NodeSkip struct {
	NodeName string
	Reason   string
}

type NoCandidateError struct {
	Skips []NodeSkip
}

func (err *NoCandidateError) Error() string {
	return "preemption found no feasible candidate node"
}

func (err *NoCandidateError) Unwrap() error {
	return ErrNoCandidate
}

type Candidate struct {
	NodeName                 string
	Node                     *Node
	Victims                  []*Pod
	VictimUIDs               []string
	NumPDBViolations         int
	HighestPriority          int32
	PrioritySum              int64
	VictimCount              int
	LatestStartedAt          time.Time
	HighestPriorityStartedAt time.Time
}

type NodeResult struct {
	NodeName         string
	Feasible         bool
	Reason           string
	Victims          []*Pod
	VictimUIDs       []string
	NumPDBViolations int
	Candidate        *Candidate
}

type Plan struct {
	NodeName          string
	Node              *Node
	Victims           []*Pod
	VictimUIDs        []string
	NumPDBViolations  int
	NominatedNodeName string
	Candidate         *Candidate
}
