package gang

import (
	"fmt"
	"sort"
)

// Topology is a Rack -> Node -> NUMA -> NVLink island -> GPU hierarchy.
//
// Racks and nodes are the scheduling boundaries used for cross-machine
// communication scoring. NUMAs and islands are the affinity domains used by the
// STRICT_NVLINK and SAME_NUMA hard constraints. A worker never spans nodes.
//
// IDs may be omitted for topology elements. Normalize/Compile fills them with
// deterministic names. GPU IDs must be unique within a topology when supplied.
type Topology struct {
	Racks []Rack `json:"racks"`

	compiled   bool
	gpuByID    map[string]*GPU
	nodeByID   map[string]*Node
	numaByID   map[string]*NUMA
	islandByID map[string]*Island
	rackByID   map[string]*Rack
}

// Rack groups nodes that share a rack-level network domain.
type Rack struct {
	ID       string `json:"id"`
	SwitchID string `json:"switch_id,omitempty"`
	Nodes    []Node `json:"nodes"`
}

// Node is one physical machine. SwitchID identifies its top-of-rack (or
// equivalent) switch and is used for the minimum-switch-hop tie breaker.
type Node struct {
	ID       string `json:"id"`
	RackID   string `json:"rack_id,omitempty"`
	SwitchID string `json:"switch_id,omitempty"`
	NUMAs    []NUMA `json:"numas"`
}

// NUMA is a CPU/PCIe locality domain. A node may contain several NUMAs.
type NUMA struct {
	ID      string   `json:"id"`
	NodeID  string   `json:"node_id,omitempty"`
	Islands []Island `json:"islands"`
}

// Island is a group of GPUs connected by NVLink. An island is always wholly
// contained in one NUMA; a NUMA may contain several islands.
type Island struct {
	ID     string `json:"id"`
	NUMAID string `json:"numa_id,omitempty"`
	GPUs   []GPU  `json:"gpus"`
}

// GPU describes an allocatable accelerator. NICAffinity lists the RDMA NICs
// directly reachable with good PCIe/NUMA locality from this GPU.
type GPU struct {
	ID          string   `json:"id"`
	NodeID      string   `json:"node_id,omitempty"`
	NUMAID      string   `json:"numa_id,omitempty"`
	IslandID    string   `json:"island_id,omitempty"`
	RackID      string   `json:"rack_id,omitempty"`
	MemoryMiB   int64    `json:"memory_mib,omitempty"`
	NICAffinity []string `json:"nic_affinity,omitempty"`
}

// Normalize validates the hierarchy and fills hierarchy IDs that were omitted.
// It is idempotent and is called automatically by the scheduler and planners.
func (t *Topology) Normalize() error {
	if t == nil {
		return fmt.Errorf("gang: nil topology")
	}

	gpuIDs := make(map[string]*GPU)
	nodeIDs := make(map[string]*Node)
	numaIDs := make(map[string]*NUMA)
	islandIDs := make(map[string]*Island)
	rackIDs := make(map[string]*Rack)

	for ri := range t.Racks {
		rack := &t.Racks[ri]
		if rack.ID == "" {
			rack.ID = fmt.Sprintf("rack-%d", ri)
		}
		if _, exists := rackIDs[rack.ID]; exists {
			return fmt.Errorf("gang: duplicate rack ID %q", rack.ID)
		}
		if rack.SwitchID == "" {
			rack.SwitchID = rack.ID
		}
		rackIDs[rack.ID] = rack

		for ni := range rack.Nodes {
			node := &rack.Nodes[ni]
			if node.ID == "" {
				node.ID = fmt.Sprintf("%s/node-%d", rack.ID, ni)
			}
			if _, exists := nodeIDs[node.ID]; exists {
				return fmt.Errorf("gang: duplicate node ID %q", node.ID)
			}
			if node.RackID != "" && node.RackID != rack.ID {
				return fmt.Errorf("gang: node %q belongs to rack %q, not %q", node.ID, rack.ID, node.RackID)
			}
			node.RackID = rack.ID
			if node.SwitchID == "" {
				node.SwitchID = rack.SwitchID
			}
			nodeIDs[node.ID] = node

			for ui := range node.NUMAs {
				numa := &node.NUMAs[ui]
				if numa.ID == "" {
					numa.ID = fmt.Sprintf("%s/numa-%d", node.ID, ui)
				}
				if _, exists := numaIDs[numa.ID]; exists {
					return fmt.Errorf("gang: duplicate NUMA ID %q", numa.ID)
				}
				if numa.NodeID != "" && numa.NodeID != node.ID {
					return fmt.Errorf("gang: NUMA %q belongs to node %q, not %q", numa.ID, node.ID, numa.NodeID)
				}
				numa.NodeID = node.ID
				numaIDs[numa.ID] = numa

				for ii := range numa.Islands {
					island := &numa.Islands[ii]
					if island.ID == "" {
						island.ID = fmt.Sprintf("%s/island-%d", numa.ID, ii)
					}
					if _, exists := islandIDs[island.ID]; exists {
						return fmt.Errorf("gang: duplicate island ID %q", island.ID)
					}
					if island.NUMAID != "" && island.NUMAID != numa.ID {
						return fmt.Errorf("gang: island %q belongs to NUMA %q, not %q", island.ID, numa.ID, island.NUMAID)
					}
					island.NUMAID = numa.ID
					islandIDs[island.ID] = island

					for gi := range island.GPUs {
						gpu := &island.GPUs[gi]
						if gpu.ID == "" {
							gpu.ID = fmt.Sprintf("%s/gpu-%d", island.ID, gi)
						}
						if _, exists := gpuIDs[gpu.ID]; exists {
							return fmt.Errorf("gang: duplicate GPU ID %q", gpu.ID)
						}
						if gpu.NodeID != "" && gpu.NodeID != node.ID {
							return fmt.Errorf("gang: GPU %q belongs to node %q, not %q", gpu.ID, node.ID, gpu.NodeID)
						}
						if gpu.NUMAID != "" && gpu.NUMAID != numa.ID {
							return fmt.Errorf("gang: GPU %q belongs to NUMA %q, not %q", gpu.ID, numa.ID, gpu.NUMAID)
						}
						if gpu.IslandID != "" && gpu.IslandID != island.ID {
							return fmt.Errorf("gang: GPU %q belongs to island %q, not %q", gpu.ID, island.ID, gpu.IslandID)
						}
						if gpu.RackID != "" && gpu.RackID != rack.ID {
							return fmt.Errorf("gang: GPU %q belongs to rack %q, not %q", gpu.ID, rack.ID, gpu.RackID)
						}
						gpu.NodeID = node.ID
						gpu.NUMAID = numa.ID
						gpu.IslandID = island.ID
						gpu.RackID = rack.ID
						gpuIDs[gpu.ID] = gpu
					}
				}
			}
		}
	}

	t.gpuByID = gpuIDs
	t.nodeByID = nodeIDs
	t.numaByID = numaIDs
	t.islandByID = islandIDs
	t.rackByID = rackIDs
	t.compiled = true
	return nil
}

// Validate is an alias for Normalize.
func (t *Topology) Validate() error {
	return t.Normalize()
}

// Compile is an alias for Normalize.
func (t *Topology) Compile() error {
	return t.Normalize()
}

func (t *Topology) ensureCompiled() error {
	if t == nil {
		return fmt.Errorf("gang: nil topology")
	}
	if t.compiled && t.gpuByID != nil {
		return nil
	}
	return t.Normalize()
}

// Rack returns a rack by ID.
func (t *Topology) Rack(id string) (*Rack, bool) {
	if t.ensureCompiled() != nil {
		return nil, false
	}
	r, ok := t.rackByID[id]
	return r, ok
}

// Node returns a node by ID.
func (t *Topology) Node(id string) (*Node, bool) {
	if t.ensureCompiled() != nil {
		return nil, false
	}
	n, ok := t.nodeByID[id]
	return n, ok
}

// NUMA returns a NUMA domain by ID.
func (t *Topology) NUMA(id string) (*NUMA, bool) {
	if t.ensureCompiled() != nil {
		return nil, false
	}
	n, ok := t.numaByID[id]
	return n, ok
}

// Island returns an NVLink island by ID.
func (t *Topology) Island(id string) (*Island, bool) {
	if t.ensureCompiled() != nil {
		return nil, false
	}
	i, ok := t.islandByID[id]
	return i, ok
}

// GPU returns a GPU by ID.
func (t *Topology) GPU(id string) (*GPU, bool) {
	if t.ensureCompiled() != nil {
		return nil, false
	}
	g, ok := t.gpuByID[id]
	return g, ok
}

// GPUIDs returns all GPU IDs in deterministic order.
func (t *Topology) GPUIDs() []string {
	if t.ensureCompiled() != nil {
		return nil
	}
	ids := make([]string, 0, len(t.gpuByID))
	for id := range t.gpuByID {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	return ids
}

// GPUs returns every GPU in the topology. The returned pointers are owned by
// the topology and must not be mutated by callers.
func (t *Topology) GPUs() []*GPU {
	ids := t.GPUIDs()
	out := make([]*GPU, 0, len(ids))
	for _, id := range ids {
		if gpu, ok := t.gpuByID[id]; ok {
			out = append(out, gpu)
		}
	}
	return out
}

// NodeGPUs returns all GPUs of a node in deterministic order.
func (t *Topology) NodeGPUs(nodeID string) []*GPU {
	node, ok := t.Node(nodeID)
	if !ok {
		return nil
	}
	var out []*GPU
	for ni := range node.NUMAs {
		for ii := range node.NUMAs[ni].Islands {
			for gi := range node.NUMAs[ni].Islands[ii].GPUs {
				out = append(out, &node.NUMAs[ni].Islands[ii].GPUs[gi])
			}
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out
}

// NodeGPUCount returns the total number of GPUs on a node.
func (t *Topology) NodeGPUCount(nodeID string) int {
	return len(t.NodeGPUs(nodeID))
}

// SwitchHops returns the minimum modeled switch hop count between two nodes:
// 0 for the same node, 1 for the same switch, 2 for the same rack, and 3 for
// nodes in different racks. This intentionally models a conventional two-tier
// rack fabric without requiring an external network library.
func (t *Topology) SwitchHops(nodeA, nodeB string) (int, error) {
	if err := t.ensureCompiled(); err != nil {
		return 0, err
	}
	a, ok := t.nodeByID[nodeA]
	if !ok {
		return 0, fmt.Errorf("gang: unknown node %q", nodeA)
	}
	b, ok := t.nodeByID[nodeB]
	if !ok {
		return 0, fmt.Errorf("gang: unknown node %q", nodeB)
	}
	if a.ID == b.ID {
		return 0, nil
	}
	if a.SwitchID != "" && a.SwitchID == b.SwitchID {
		return 1, nil
	}
	if a.RackID == b.RackID {
		return 2, nil
	}
	return 3, nil
}

// LinkCost is the hierarchical communication cost between two GPUs. It is zero
// within an NVLink island, then increases through NUMA, node, switch, rack and
// cross-rack boundaries. Allocating a pair with lower cost is always preferred.
func (t *Topology) LinkCost(gpuA, gpuB string) (int64, error) {
	if err := t.ensureCompiled(); err != nil {
		return 0, err
	}
	a, ok := t.gpuByID[gpuA]
	if !ok {
		return 0, fmt.Errorf("gang: unknown GPU %q", gpuA)
	}
	b, ok := t.gpuByID[gpuB]
	if !ok {
		return 0, fmt.Errorf("gang: unknown GPU %q", gpuB)
	}
	if a.ID == b.ID || a.IslandID == b.IslandID {
		return 0, nil
	}
	if a.NUMAID == b.NUMAID {
		return 1, nil
	}
	if a.NodeID == b.NodeID {
		return 4, nil
	}
	hops, err := t.SwitchHops(a.NodeID, b.NodeID)
	if err != nil {
		return 0, err
	}
	if a.RackID == b.RackID {
		return int64(8 + hops), nil
	}
	return int64(16 + hops), nil
}
