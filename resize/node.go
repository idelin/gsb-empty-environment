package resize

// NodeState tracks the node's capacity and the committed AllocatedResources
// sum across registered pods. All admission arithmetic is exact integer math.
type NodeState struct {
	Name      string
	Capacity  Resources
	Reserved  Resources // system/kubelet reserved; effective allocatable = Capacity - Reserved
	Allocated Resources // sum of committed per-container request allocations
}

// NewNodeState creates a node with the given total capacity.
func NewNodeState(name string, capacity Resources) *NodeState {
	return &NodeState{Name: name, Capacity: capacity}
}

// Allocatable returns capacity minus reserved (component-wise, floored at 0).
func (n *NodeState) Allocatable() Resources {
	return Resources{
		CPUMillis:   maxInt64(0, n.Capacity.CPUMillis-n.Reserved.CPUMillis),
		MemoryBytes: maxInt64(0, n.Capacity.MemoryBytes-n.Reserved.MemoryBytes),
	}
}

// Free returns allocatable minus currently allocated.
func (n *NodeState) Free() Resources {
	alloc := n.Allocatable()
	return Resources{
		CPUMillis:   maxInt64(0, alloc.CPUMillis-n.Allocated.CPUMillis),
		MemoryBytes: maxInt64(0, alloc.MemoryBytes-n.Allocated.MemoryBytes),
	}
}

// ProjectedAllocated returns the node allocation after replacing podKey's old
// committed request total with newPodRequests. It assumes oldPodRequests is
// already included in Allocated.
func (n *NodeState) ProjectedAllocated(oldPodRequests, newPodRequests Resources) Resources {
	return Resources{
		CPUMillis:   n.Allocated.CPUMillis - oldPodRequests.CPUMillis + newPodRequests.CPUMillis,
		MemoryBytes: n.Allocated.MemoryBytes - oldPodRequests.MemoryBytes + newPodRequests.MemoryBytes,
	}
}

// CanAdmit reports whether projected allocation fits the allocatable capacity.
func (n *NodeState) CanAdmit(projected Resources) bool {
	return projected.FitsExact(n.Allocatable())
}

// AddAllocated adds committed requests (pod registration).
func (n *NodeState) AddAllocated(r Resources) {
	n.Allocated = n.Allocated.Add(r)
}

// SubAllocated removes committed requests (pod removal).
func (n *NodeState) SubAllocated(r Resources) {
	n.Allocated = Resources{
		CPUMillis:   maxInt64(0, n.Allocated.CPUMillis-r.CPUMillis),
		MemoryBytes: maxInt64(0, n.Allocated.MemoryBytes-r.MemoryBytes),
	}
}

// Commit replaces the allocation delta for a pod after a successful resize.
func (n *NodeState) CommitResize(oldPodRequests, newPodRequests Resources) {
	n.Allocated = n.ProjectedAllocated(oldPodRequests, newPodRequests)
}

// Snapshot returns an exported DTO.
func (n *NodeState) Snapshot(queued int) NodeSnapshot {
	return NodeSnapshot{
		Name:        n.Name,
		Capacity:    n.Capacity,
		Reserved:    n.Reserved,
		Allocatable: n.Allocatable(),
		Allocated:   n.Allocated,
		Free:        n.Free(),
		Queued:      queued,
	}
}

// podRequestTotal sums the Requests across containers of a spec.
func podRequestTotal(spec PodSpec) Resources {
	var total Resources
	for _, c := range spec.Containers {
		total = total.Add(c.Resources.Requests)
	}
	return total
}

// requirementSlice extracts per-container requirements in spec order.
func requirementSlice(spec PodSpec) []ResourceRequirements {
	out := make([]ResourceRequirements, len(spec.Containers))
	for i, c := range spec.Containers {
		out[i] = c.Resources
	}
	return out
}
