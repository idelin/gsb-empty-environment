package cassandra

import (
	"errors"
	"fmt"
	"hash/fnv"
	"sort"
)

// Node describes one Cassandra node in the simulated cluster.
type Node struct {
	// Address is the unique node identifier used by the transport.
	Address string
	// DC is the datacenter the node belongs to.
	DC string
	// Rack is the fault domain within the datacenter.
	Rack string
}

// Topology is an immutable description of the cluster layout.
type Topology struct {
	nodes     []Node
	byAddress map[string]Node
	dcs       []string
	byDC      map[string][]Node
}

// NewTopology validates and indexes the supplied nodes. Node addresses must
// be unique.
func NewTopology(nodes []Node) (*Topology, error) {
	if len(nodes) == 0 {
		return nil, errors.New("cassandra: topology requires at least one node")
	}
	topology := &Topology{
		byAddress: make(map[string]Node, len(nodes)),
		byDC:      make(map[string][]Node),
	}
	seenDC := make(map[string]struct{})
	for _, node := range nodes {
		if node.Address == "" {
			return nil, errors.New("cassandra: node address must not be empty")
		}
		if node.DC == "" {
			return nil, fmt.Errorf("cassandra: node %q has empty datacenter", node.Address)
		}
		if _, ok := topology.byAddress[node.Address]; ok {
			return nil, fmt.Errorf("cassandra: duplicate node address %q", node.Address)
		}
		topology.byAddress[node.Address] = node
		topology.byDC[node.DC] = append(topology.byDC[node.DC], node)
		if _, ok := seenDC[node.DC]; !ok {
			seenDC[node.DC] = struct{}{}
			topology.dcs = append(topology.dcs, node.DC)
		}
	}
	sort.Strings(topology.dcs)
	for _, dc := range topology.dcs {
		dcNodes := topology.byDC[dc]
		sort.Slice(dcNodes, func(i, j int) bool { return dcNodes[i].Address < dcNodes[j].Address })
		topology.byDC[dc] = dcNodes
		topology.nodes = append(topology.nodes, dcNodes...)
	}
	return topology, nil
}

// Nodes returns all cluster nodes ordered by datacenter then address.
func (t *Topology) Nodes() []Node {
	out := make([]Node, len(t.nodes))
	copy(out, t.nodes)
	return out
}

// Datacenters returns the sorted, de-duplicated datacenter names.
func (t *Topology) Datacenters() []string {
	out := make([]string, len(t.dcs))
	copy(out, t.dcs)
	return out
}

// NodesInDC returns the sorted nodes belonging to dc.
func (t *Topology) NodesInDC(dc string) []Node {
	dcNodes := t.byDC[dc]
	out := make([]Node, len(dcNodes))
	copy(out, dcNodes)
	return out
}

// Lookup returns the node for an address.
func (t *Topology) Lookup(address string) (Node, bool) {
	node, ok := t.byAddress[address]
	return node, ok
}

// tokenOf deterministically maps a partition key onto the ring using
// FNV-1a 64 so placement is stable across coordinator instances.
func tokenOf(key string) uint64 {
	hasher := fnv.New64a()
	hasher.Write([]byte(key))
	return hasher.Sum64()
}

// ringOrder returns the node addresses of dc sorted by their distance from
// the partition token. Ties break on address for determinism.
func (t *Topology) ringOrder(dc, key string) []Node {
	token := tokenOf(key)
	dcNodes := append([]Node(nil), t.byDC[dc]...)
	sort.Slice(dcNodes, func(i, j int) bool {
		ti := tokenOf(dcNodes[i].Address) - token
		tj := tokenOf(dcNodes[j].Address) - token
		if ti != tj {
			return ti < tj
		}
		return dcNodes[i].Address < dcNodes[j].Address
	})
	return dcNodes
}

// ReplicasFor computes NetworkTopologyStrategy style replicas for key.
// rf maps each datacenter to its replication factor; datacenters missing
// from the map get zero replicas. Replicas are spread across racks first
// and addresses are returned in a stable per-DC order.
func (t *Topology) ReplicasFor(key string, rf map[string]int) ([]string, error) {
	var replicas []string
	for _, dc := range t.dcs {
		factor := rf[dc]
		if factor < 0 {
			return nil, fmt.Errorf("cassandra: negative replication factor for dc %q", dc)
		}
		if factor == 0 {
			continue
		}
		ordered := t.ringOrder(dc, key)
		if factor > len(ordered) {
			return nil, fmt.Errorf(
				"cassandra: replication factor %d for dc %q exceeds %d nodes",
				factor, dc, len(ordered))
		}
		selected := selectRackAware(ordered, factor)
		for _, node := range selected {
			replicas = append(replicas, node.Address)
		}
	}
	if len(replicas) == 0 {
		return nil, errors.New("cassandra: replication factors select no replicas")
	}
	return replicas, nil
}

// selectRackAware walks the token-ordered nodes and prefers distinct racks,
// falling back to additional nodes when the datacenter has fewer racks than
// the requested factor.
func selectRackAware(ordered []Node, factor int) []Node {
	selected := make([]Node, 0, factor)
	usedRacks := make(map[string]struct{})
	used := make(map[string]struct{})
	for len(selected) < factor {
		progressed := false
		for _, node := range ordered {
			if len(selected) == factor {
				break
			}
			if _, ok := used[node.Address]; ok {
				continue
			}
			if _, ok := usedRacks[node.Rack]; ok {
				continue
			}
			selected = append(selected, node)
			used[node.Address] = struct{}{}
			usedRacks[node.Rack] = struct{}{}
			progressed = true
		}
		if !progressed {
			for _, node := range ordered {
				if len(selected) == factor {
					break
				}
				if _, ok := used[node.Address]; ok {
					continue
				}
				selected = append(selected, node)
				used[node.Address] = struct{}{}
			}
		}
	}
	return selected
}
