package topologymanager

import (
	"errors"
	"fmt"
	"sort"
	"sync"
	"sync/atomic"
)

var (
	// ErrInsufficientResources is returned when no atomic reservation can fit.
	ErrInsufficientResources = errors.New("insufficient topology resources")
	// ErrLeaseNotFound is returned when releasing an unknown container lease.
	ErrLeaseNotFound = errors.New("active container lease not found")
	// ErrInvalidTopology is returned for inconsistent node/device topology.
	ErrInvalidTopology = errors.New("invalid NUMA topology")
)

// HugePageTopology describes huge-page capacity on one NUMA node.
type HugePageTopology struct {
	SizeBytes int64
	Count     int
}

// PCIDevice describes a GPU, NIC or other PCIe device and its local NUMA node.
type PCIDevice struct {
	ID       string
	Class    ResourceClass
	NUMANode int
	Vendor   string
	Model    string
}

// NUMANodeTopology describes one NUMA node and its exclusive resources.
type NUMANodeTopology struct {
	ID          int
	CPUIDs      []int
	MemoryBytes int64
	HugePages   []HugePageTopology
	Devices     []PCIDevice
}

// Topology is the static heterogeneous node topology.
type Topology struct {
	Nodes []NUMANodeTopology
}

// Validate checks node IDs, resource ownership references and unique IDs.
func (t Topology) Validate() error {
	if len(t.Nodes) == 0 {
		return fmt.Errorf("%w: at least one NUMA node is required", ErrInvalidTopology)
	}
	nodeIDs := make(map[int]struct{}, len(t.Nodes))
	cpuIDs := make(map[int]struct{})
	deviceIDs := make(map[string]struct{})
	for _, node := range t.Nodes {
		if node.ID < 0 || node.ID >= 64 {
			return fmt.Errorf("%w: NUMA node ID %d outside 0..63", ErrInvalidTopology, node.ID)
		}
		if _, exists := nodeIDs[node.ID]; exists {
			return fmt.Errorf("%w: duplicate NUMA node ID %d", ErrInvalidTopology, node.ID)
		}
		nodeIDs[node.ID] = struct{}{}
		if node.MemoryBytes < 0 {
			return fmt.Errorf("%w: node %d has negative memory", ErrInvalidTopology, node.ID)
		}
		for _, cpuID := range node.CPUIDs {
			if _, exists := cpuIDs[cpuID]; exists {
				return fmt.Errorf("%w: CPU %d appears on multiple NUMA nodes", ErrInvalidTopology, cpuID)
			}
			cpuIDs[cpuID] = struct{}{}
		}
		for _, hugePage := range node.HugePages {
			if hugePage.SizeBytes <= 0 || hugePage.Count < 0 {
				return fmt.Errorf("%w: node %d has invalid huge-page entry %+v", ErrInvalidTopology, node.ID, hugePage)
			}
		}
		for _, device := range node.Devices {
			if device.ID == "" {
				return fmt.Errorf("%w: node %d has an empty PCIe device ID", ErrInvalidTopology, node.ID)
			}
			if _, exists := deviceIDs[device.ID]; exists {
				return fmt.Errorf("%w: duplicate PCIe device ID %q", ErrInvalidTopology, device.ID)
			}
			deviceIDs[device.ID] = struct{}{}
			if _, ok := nodeIDs[device.NUMANode]; !ok || device.NUMANode != node.ID {
				return fmt.Errorf("%w: device %q on node %d references NUMA node %d", ErrInvalidTopology, device.ID, node.ID, device.NUMANode)
			}
			if device.Class == "" {
				return fmt.Errorf("%w: device %q has an empty class", ErrInvalidTopology, device.ID)
			}
		}
	}
	return nil
}

// Node returns the topology node with id.
func (t Topology) Node(id int) (NUMANodeTopology, bool) {
	for _, node := range t.Nodes {
		if node.ID == id {
			return node, true
		}
	}
	return NUMANodeTopology{}, false
}

// DeviceRequest requests a count of devices in one PCIe class.
type DeviceRequest struct {
	Class ResourceClass
	Count int
}

// ResourceRequest describes concrete exclusive resources needed by a
// container. All selections are constrained to the coordinator affinity.
type ResourceRequest struct {
	CPUCores    int
	MemoryBytes int64
	HugePages   map[int64]int
	PCIDevices  []DeviceRequest

	// PreferredCPUs are tried first, enabling InitContainer-to-app reuse.
	PreferredCPUs []int

	// PreferredDevices are tried first, enabling GPU/NIC reuse.
	PreferredDevices []string
}

// HugePageAllocation is one committed huge-page reservation on a node.
type HugePageAllocation struct {
	Node      int
	SizeBytes int64
	Count     int
}

// ResourceAssignment is the immutable-by-convention result of a reservation.
type ResourceAssignment struct {
	ContainerID  string
	PodID        string
	Affinity     Mask
	CPUIDs       []int
	MemoryByNode map[int]int64
	HugePages    []HugePageAllocation
	DeviceIDs    []string
}

// Clone returns a copy safe for callers.
func (a ResourceAssignment) Clone() ResourceAssignment {
	clone := a
	clone.CPUIDs = append([]int(nil), a.CPUIDs...)
	clone.DeviceIDs = append([]string(nil), a.DeviceIDs...)
	clone.MemoryByNode = make(map[int]int64, len(a.MemoryByNode))
	for node, bytes := range a.MemoryByNode {
		clone.MemoryByNode[node] = bytes
	}
	clone.HugePages = append([]HugePageAllocation(nil), a.HugePages...)
	return clone
}

// Lease represents an active exclusive resource reservation.
type Lease struct {
	assignment  ResourceAssignment
	inventory   *Inventory
	releaseOnce sync.Once
	released    atomic.Bool
}

// Assignment returns a copy of the committed assignment.
func (l *Lease) Assignment() ResourceAssignment {
	if l == nil {
		return ResourceAssignment{}
	}
	return l.assignment.Clone()
}

// ContainerID returns the lease owner.
func (l *Lease) ContainerID() string { return l.assignment.ContainerID }

// PodID returns the owning pod, when set.
func (l *Lease) PodID() string { return l.assignment.PodID }

// Affinity returns the committed NUMA mask.
func (l *Lease) Affinity() Mask { return l.assignment.Affinity }

// CPUs returns allocated logical CPU IDs.
func (l *Lease) CPUs() []int { return append([]int(nil), l.assignment.CPUIDs...) }

// Devices returns allocated PCIe device IDs.
func (l *Lease) Devices() []string { return append([]string(nil), l.assignment.DeviceIDs...) }

// Released reports whether the lease has already been returned.
func (l *Lease) Released() bool { return l.released.Load() }

// Release atomically returns all exclusive resources to the inventory. It is
// safe to call multiple times; the first call performs the release.
func (l *Lease) Release() error {
	if l == nil || l.inventory == nil {
		return ErrLeaseNotFound
	}
	var releaseErr error
	l.releaseOnce.Do(func() {
		_, releaseErr = l.inventory.ReleaseContainer(l.assignment.ContainerID)
	})
	return releaseErr
}

type hugePageKey struct {
	node      int
	sizeBytes int64
}

// Inventory is a concurrency-safe exclusive resource ledger. Every Reserve
// operation computes a complete assignment before mutating state, so a failed
// request cannot partially consume resources. Release is atomic under the
// same lock.
type Inventory struct {
	mu       sync.Mutex
	topology Topology

	cpuOwner        map[int]string
	memoryAllocated map[int]int64
	hugeAllocated   map[hugePageKey]int
	deviceOwner     map[string]string
	leases          map[string]*Lease
}

// NewInventory creates an empty ledger for topology.
func NewInventory(topology Topology) (*Inventory, error) {
	if err := topology.Validate(); err != nil {
		return nil, err
	}
	return &Inventory{
		topology:        topology,
		cpuOwner:        make(map[int]string),
		memoryAllocated: make(map[int]int64),
		hugeAllocated:   make(map[hugePageKey]int),
		deviceOwner:     make(map[string]string),
		leases:          make(map[string]*Lease),
	}, nil
}

// Topology returns the validated static topology.
func (inv *Inventory) Topology() Topology {
	inv.mu.Lock()
	defer inv.mu.Unlock()
	return inv.topology
}

// AllNodeMask returns a mask containing every topology NUMA node.
func (inv *Inventory) AllNodeMask() Mask {
	inv.mu.Lock()
	defer inv.mu.Unlock()
	nodes := make([]int, 0, len(inv.topology.Nodes))
	for _, node := range inv.topology.Nodes {
		nodes = append(nodes, node.ID)
	}
	mask, err := MaskFromNodes(nodes...)
	if err != nil {
		panic(err)
	}
	return mask
}

// Snapshot is a point-in-time view of ownership and allocations.
type Snapshot struct {
	CPUOwner        map[int]string
	MemoryAllocated map[int]int64
	HugeAllocated   map[HugePageAllocation]int
	DeviceOwner     map[string]string
	LeaseIDs        []string
}

// Snapshot copies current ledger state for tests and observability.
func (inv *Inventory) Snapshot() Snapshot {
	inv.mu.Lock()
	defer inv.mu.Unlock()
	snapshot := Snapshot{
		CPUOwner:        make(map[int]string, len(inv.cpuOwner)),
		MemoryAllocated: make(map[int]int64, len(inv.memoryAllocated)),
		HugeAllocated:   make(map[HugePageAllocation]int, len(inv.hugeAllocated)),
		DeviceOwner:     make(map[string]string, len(inv.deviceOwner)),
		LeaseIDs:        make([]string, 0, len(inv.leases)),
	}
	for cpuID, owner := range inv.cpuOwner {
		snapshot.CPUOwner[cpuID] = owner
	}
	for node, bytes := range inv.memoryAllocated {
		snapshot.MemoryAllocated[node] = bytes
	}
	for key, count := range inv.hugeAllocated {
		snapshot.HugeAllocated[HugePageAllocation{Node: key.node, SizeBytes: key.sizeBytes}] = count
	}
	for deviceID, owner := range inv.deviceOwner {
		snapshot.DeviceOwner[deviceID] = owner
	}
	for containerID := range inv.leases {
		snapshot.LeaseIDs = append(snapshot.LeaseIDs, containerID)
	}
	sort.Strings(snapshot.LeaseIDs)
	return snapshot
}

// Lease returns a copy of an active lease assignment.
func (inv *Inventory) Lease(containerID string) (ResourceAssignment, bool) {
	inv.mu.Lock()
	defer inv.mu.Unlock()
	lease, ok := inv.leases[containerID]
	if !ok {
		return ResourceAssignment{}, false
	}
	return lease.assignment.Clone(), true
}

// Reserve atomically reserves all requested resources within affinity.
func (inv *Inventory) Reserve(containerID, podID string, affinity Mask, request ResourceRequest) (*Lease, error) {
	if containerID == "" {
		return nil, fmt.Errorf("container ID is required")
	}
	if affinity.IsZero() {
		return nil, fmt.Errorf("%w: empty NUMA affinity for container %q", ErrInsufficientResources, containerID)
	}
	if request.CPUCores < 0 || request.MemoryBytes < 0 {
		return nil, fmt.Errorf("resource request for %q contains negative quantities", containerID)
	}
	for size, count := range request.HugePages {
		if size <= 0 || count < 0 {
			return nil, fmt.Errorf("invalid huge-page request size=%d count=%d", size, count)
		}
	}
	for _, deviceRequest := range request.PCIDevices {
		if deviceRequest.Count < 0 || deviceRequest.Class == "" {
			return nil, fmt.Errorf("invalid PCIe request %+v", deviceRequest)
		}
	}

	inv.mu.Lock()
	defer inv.mu.Unlock()
	if _, exists := inv.leases[containerID]; exists {
		return nil, fmt.Errorf("container %q already has an active lease", containerID)
	}
	allowedNodes := affinity.Nodes()
	for _, nodeID := range allowedNodes {
		if _, ok := inv.topology.Node(nodeID); !ok {
			return nil, fmt.Errorf("%w: affinity references unknown NUMA node %d", ErrInsufficientResources, nodeID)
		}
	}

	assignment := ResourceAssignment{
		ContainerID:  containerID,
		PodID:        podID,
		Affinity:     affinity,
		MemoryByNode: make(map[int]int64),
	}

	cpuIDs, err := inv.selectCPUsLocked(allowedNodes, request)
	if err != nil {
		return nil, err
	}
	assignment.CPUIDs = cpuIDs

	memoryByNode, err := inv.selectMemoryLocked(allowedNodes, request.MemoryBytes)
	if err != nil {
		return nil, err
	}
	assignment.MemoryByNode = memoryByNode

	hugePages, err := inv.selectHugePagesLocked(allowedNodes, request.HugePages)
	if err != nil {
		return nil, err
	}
	assignment.HugePages = hugePages

	deviceIDs, err := inv.selectDevicesLocked(allowedNodes, request)
	if err != nil {
		return nil, err
	}
	assignment.DeviceIDs = deviceIDs

	for _, cpuID := range assignment.CPUIDs {
		inv.cpuOwner[cpuID] = containerID
	}
	for node, bytes := range assignment.MemoryByNode {
		inv.memoryAllocated[node] += bytes
	}
	for _, allocation := range assignment.HugePages {
		key := hugePageKey{node: allocation.Node, sizeBytes: allocation.SizeBytes}
		inv.hugeAllocated[key] += allocation.Count
	}
	for _, deviceID := range assignment.DeviceIDs {
		inv.deviceOwner[deviceID] = containerID
	}

	lease := &Lease{assignment: assignment.Clone(), inventory: inv}
	inv.leases[containerID] = lease
	return lease, nil
}

func (inv *Inventory) selectCPUsLocked(allowedNodes []int, request ResourceRequest) ([]int, error) {
	available := make([]int, 0)
	for _, nodeID := range allowedNodes {
		node, _ := inv.topology.Node(nodeID)
		for _, cpuID := range node.CPUIDs {
			if _, owned := inv.cpuOwner[cpuID]; !owned {
				available = append(available, cpuID)
			}
		}
	}
	sort.Ints(available)

	selected := make([]int, 0, request.CPUCores)
	selectedSet := make(map[int]struct{}, request.CPUCores)
	for _, preferredCPU := range request.PreferredCPUs {
		if len(selected) >= request.CPUCores {
			break
		}
		if !containsInt(allowedNodes, inv.nodeForCPU(preferredCPU)) {
			continue
		}
		if _, owned := inv.cpuOwner[preferredCPU]; owned {
			continue
		}
		if _, already := selectedSet[preferredCPU]; already {
			continue
		}
		selected = append(selected, preferredCPU)
		selectedSet[preferredCPU] = struct{}{}
	}
	for _, cpuID := range available {
		if len(selected) >= request.CPUCores {
			break
		}
		if _, already := selectedSet[cpuID]; already {
			continue
		}
		selected = append(selected, cpuID)
		selectedSet[cpuID] = struct{}{}
	}
	if len(selected) < request.CPUCores {
		return nil, fmt.Errorf("%w: need %d exclusive CPUs in %s, found %d", ErrInsufficientResources, request.CPUCores, MaskFromNodesSorted(allowedNodes), len(selected))
	}
	sort.Ints(selected)
	return selected, nil
}

func (inv *Inventory) nodeForCPU(cpuID int) int {
	for _, node := range inv.topology.Nodes {
		for _, candidate := range node.CPUIDs {
			if candidate == cpuID {
				return node.ID
			}
		}
	}
	return -1
}

func (inv *Inventory) selectMemoryLocked(allowedNodes []int, requestedBytes int64) (map[int]int64, error) {
	selected := make(map[int]int64)
	remaining := requestedBytes
	for _, nodeID := range allowedNodes {
		if remaining == 0 {
			break
		}
		node, _ := inv.topology.Node(nodeID)
		allocated := inv.memoryAllocated[nodeID]
		available := node.MemoryBytes - allocated
		if available <= 0 {
			continue
		}
		take := minInt64(remaining, available)
		selected[nodeID] = take
		remaining -= take
	}
	if remaining > 0 {
		return nil, fmt.Errorf("%w: need %d memory bytes in %s, remaining %d", ErrInsufficientResources, requestedBytes, MaskFromNodesSorted(allowedNodes), remaining)
	}
	return selected, nil
}

func (inv *Inventory) selectHugePagesLocked(allowedNodes []int, requests map[int64]int) ([]HugePageAllocation, error) {
	sizes := make([]int64, 0, len(requests))
	for size := range requests {
		sizes = append(sizes, size)
	}
	sort.Slice(sizes, func(i, j int) bool { return sizes[i] < sizes[j] })

	allocations := make([]HugePageAllocation, 0)
	for _, size := range sizes {
		remaining := requests[size]
		for _, nodeID := range allowedNodes {
			if remaining == 0 {
				break
			}
			node, _ := inv.topology.Node(nodeID)
			capacity := 0
			for _, page := range node.HugePages {
				if page.SizeBytes == size {
					capacity = page.Count
					break
				}
			}
			used := inv.hugeAllocated[hugePageKey{node: nodeID, sizeBytes: size}]
			available := capacity - used
			if available <= 0 {
				continue
			}
			take := minInt(remaining, available)
			allocations = append(allocations, HugePageAllocation{Node: nodeID, SizeBytes: size, Count: take})
			remaining -= take
		}
		if remaining > 0 {
			return nil, fmt.Errorf("%w: need %d huge pages of %d bytes in %s, remaining %d", ErrInsufficientResources, requests[size], size, MaskFromNodesSorted(allowedNodes), remaining)
		}
	}
	return allocations, nil
}

func (inv *Inventory) selectDevicesLocked(allowedNodes []int, request ResourceRequest) ([]string, error) {
	selected := make([]string, 0)
	selectedSet := make(map[string]struct{})
	for _, deviceRequest := range request.PCIDevices {
		remaining := deviceRequest.Count
		preferred := make([]string, 0)
		for _, deviceID := range request.PreferredDevices {
			device, ok := inv.deviceByID(deviceID)
			if !ok || device.Class != deviceRequest.Class {
				continue
			}
			if !containsInt(allowedNodes, device.NUMANode) {
				continue
			}
			if _, owned := inv.deviceOwner[deviceID]; owned {
				continue
			}
			if _, already := selectedSet[deviceID]; already {
				continue
			}
			preferred = append(preferred, deviceID)
		}
		for _, deviceID := range preferred {
			if remaining == 0 {
				break
			}
			selected = append(selected, deviceID)
			selectedSet[deviceID] = struct{}{}
			remaining--
		}

		candidates := make([]PCIDevice, 0)
		for _, nodeID := range allowedNodes {
			node, _ := inv.topology.Node(nodeID)
			for _, device := range node.Devices {
				if device.Class != deviceRequest.Class {
					continue
				}
				if _, owned := inv.deviceOwner[device.ID]; owned {
					continue
				}
				if _, already := selectedSet[device.ID]; already {
					continue
				}
				candidates = append(candidates, device)
			}
		}
		sort.Slice(candidates, func(i, j int) bool {
			if candidates[i].NUMANode != candidates[j].NUMANode {
				return candidates[i].NUMANode < candidates[j].NUMANode
			}
			return candidates[i].ID < candidates[j].ID
		})
		for _, device := range candidates {
			if remaining == 0 {
				break
			}
			selected = append(selected, device.ID)
			selectedSet[device.ID] = struct{}{}
			remaining--
		}
		if remaining > 0 {
			return nil, fmt.Errorf("%w: need %d %s PCIe device(s) in %s, remaining %d", ErrInsufficientResources, deviceRequest.Count, deviceRequest.Class, MaskFromNodesSorted(allowedNodes), remaining)
		}
	}
	sort.Strings(selected)
	return selected, nil
}

func (inv *Inventory) deviceByID(deviceID string) (PCIDevice, bool) {
	for _, node := range inv.topology.Nodes {
		for _, device := range node.Devices {
			if device.ID == deviceID {
				return device, true
			}
		}
	}
	return PCIDevice{}, false
}

// ReleaseContainer atomically removes the lease and returns every exclusive
// CPU, memory, huge-page and PCIe resource.
func (inv *Inventory) ReleaseContainer(containerID string) (*Lease, error) {
	inv.mu.Lock()
	defer inv.mu.Unlock()
	lease, ok := inv.leases[containerID]
	if !ok {
		return nil, fmt.Errorf("%w: %q", ErrLeaseNotFound, containerID)
	}
	delete(inv.leases, containerID)

	for _, cpuID := range lease.assignment.CPUIDs {
		delete(inv.cpuOwner, cpuID)
	}
	for node, bytes := range lease.assignment.MemoryByNode {
		inv.memoryAllocated[node] -= bytes
		if inv.memoryAllocated[node] <= 0 {
			delete(inv.memoryAllocated, node)
		}
	}
	for _, allocation := range lease.assignment.HugePages {
		key := hugePageKey{node: allocation.Node, sizeBytes: allocation.SizeBytes}
		inv.hugeAllocated[key] -= allocation.Count
		if inv.hugeAllocated[key] <= 0 {
			delete(inv.hugeAllocated, key)
		}
	}
	for _, deviceID := range lease.assignment.DeviceIDs {
		delete(inv.deviceOwner, deviceID)
	}
	lease.released.Store(true)
	return lease, nil
}

// TransferLease moves an active lease ownership from one container to another
// without returning resources to the free pool. This is useful when an
// InitContainer hands its aligned exclusive allocation to the application
// container in the same pod.
func (inv *Inventory) TransferLease(fromContainerID, toContainerID string) (*Lease, error) {
	if toContainerID == "" {
		return nil, fmt.Errorf("destination container ID is required")
	}
	inv.mu.Lock()
	defer inv.mu.Unlock()
	lease, ok := inv.leases[fromContainerID]
	if !ok {
		return nil, fmt.Errorf("%w: source %q", ErrLeaseNotFound, fromContainerID)
	}
	if _, exists := inv.leases[toContainerID]; exists {
		return nil, fmt.Errorf("destination container %q already has a lease", toContainerID)
	}
	delete(inv.leases, fromContainerID)

	for _, cpuID := range lease.assignment.CPUIDs {
		inv.cpuOwner[cpuID] = toContainerID
	}
	for _, deviceID := range lease.assignment.DeviceIDs {
		inv.deviceOwner[deviceID] = toContainerID
	}
	lease.assignment.ContainerID = toContainerID
	inv.leases[toContainerID] = lease
	return lease, nil
}

func containsInt(values []int, target int) bool {
	for _, value := range values {
		if value == target {
			return true
		}
	}
	return false
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}

func minInt64(a, b int64) int64 {
	if a < b {
		return a
	}
	return b
}

// MaskFromNodesSorted builds a mask from a node list already in sorted order;
// it is only used in error messages.
func MaskFromNodesSorted(nodes []int) Mask {
	mask, _ := MaskFromNodes(nodes...)
	return mask
}
