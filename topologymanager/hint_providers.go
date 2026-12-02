package topologymanager

import (
	"fmt"
	"sort"
)

// CPUHints returns per-NUMA preferred single-node hints when a node has
// enough unowned exclusive CPUs. If no single node fits but the whole node
// pool can satisfy the request, it returns one non-Preferred cross-node hint.
func (inv *Inventory) CPUHints(requestedCores int) []Hint {
	if requestedCores <= 0 {
		return []Hint{{NUMANodeAffinity: MustMaskFromNodes(inv.topology.Nodes[0].ID), Preferred: true}}
	}
	inv.mu.Lock()
	defer inv.mu.Unlock()

	hints := make([]Hint, 0)
	totalFree := 0
	crossNodes := make([]int, 0)
	for _, node := range inv.topology.Nodes {
		free := 0
		for _, cpuID := range node.CPUIDs {
			if _, owned := inv.cpuOwner[cpuID]; !owned {
				free++
			}
		}
		totalFree += free
		if free > 0 {
			crossNodes = append(crossNodes, node.ID)
		}
		if free >= requestedCores {
			hints = append(hints, Hint{
				NUMANodeAffinity: MustMaskFromNodes(node.ID),
				Preferred:        true,
			})
		}
	}
	if len(hints) == 0 && totalFree >= requestedCores {
		hints = append(hints, Hint{
			NUMANodeAffinity: MustMaskFromNodes(crossNodes...),
			Preferred:        false,
		})
	}
	return hints
}

// MemoryHints returns feasible per-node memory hints and a cross-node fallback.
func (inv *Inventory) MemoryHints(requestedBytes int64) []Hint {
	if requestedBytes <= 0 {
		return []Hint{{NUMANodeAffinity: MustMaskFromNodes(inv.topology.Nodes[0].ID), Preferred: true}}
	}
	inv.mu.Lock()
	defer inv.mu.Unlock()

	hints := make([]Hint, 0)
	totalFree := int64(0)
	crossNodes := make([]int, 0)
	for _, node := range inv.topology.Nodes {
		available := node.MemoryBytes - inv.memoryAllocated[node.ID]
		if available < 0 {
			available = 0
		}
		totalFree += available
		if available > 0 {
			crossNodes = append(crossNodes, node.ID)
		}
		if available >= requestedBytes {
			hints = append(hints, Hint{
				NUMANodeAffinity: MustMaskFromNodes(node.ID),
				Preferred:        true,
			})
		}
	}
	if len(hints) == 0 && totalFree >= requestedBytes {
		hints = append(hints, Hint{
			NUMANodeAffinity: MustMaskFromNodes(crossNodes...),
			Preferred:        false,
		})
	}
	return hints
}

// HugePageHints returns feasible per-node huge-page hints for one page size.
func (inv *Inventory) HugePageHints(sizeBytes int64, count int) []Hint {
	if count <= 0 {
		return nil
	}
	inv.mu.Lock()
	defer inv.mu.Unlock()

	hints := make([]Hint, 0)
	totalFree := 0
	crossNodes := make([]int, 0)
	for _, node := range inv.topology.Nodes {
		capacity := 0
		for _, page := range node.HugePages {
			if page.SizeBytes == sizeBytes {
				capacity = page.Count
				break
			}
		}
		used := inv.hugeAllocated[hugePageKey{node: node.ID, sizeBytes: sizeBytes}]
		free := capacity - used
		if free < 0 {
			free = 0
		}
		totalFree += free
		if free > 0 {
			crossNodes = append(crossNodes, node.ID)
		}
		if free >= count {
			hints = append(hints, Hint{
				NUMANodeAffinity: MustMaskFromNodes(node.ID),
				Preferred:        true,
			})
		}
	}
	if len(hints) == 0 && totalFree >= count {
		hints = append(hints, Hint{
			NUMANodeAffinity: MustMaskFromNodes(crossNodes...),
			Preferred:        false,
		})
	}
	return hints
}

// PCIeHints returns per-NUMA hints for free devices of one class.
func (inv *Inventory) PCIeHints(class ResourceClass, count int) []Hint {
	if count <= 0 {
		return nil
	}
	inv.mu.Lock()
	defer inv.mu.Unlock()

	hints := make([]Hint, 0)
	totalFree := 0
	crossNodes := make([]int, 0)
	for _, node := range inv.topology.Nodes {
		free := 0
		for _, device := range node.Devices {
			if device.Class != class {
				continue
			}
			if _, owned := inv.deviceOwner[device.ID]; !owned {
				free++
			}
		}
		totalFree += free
		if free > 0 {
			crossNodes = append(crossNodes, node.ID)
		}
		if free >= count {
			hints = append(hints, Hint{
				NUMANodeAffinity: MustMaskFromNodes(node.ID),
				Preferred:        true,
			})
		}
	}
	if len(hints) == 0 && totalFree >= count {
		hints = append(hints, Hint{
			NUMANodeAffinity: MustMaskFromNodes(crossNodes...),
			Preferred:        false,
		})
	}
	return hints
}

// ProviderHintsForRequest builds one ProviderHints set per requested resource
// dimension using the current ledger availability.
func (inv *Inventory) ProviderHintsForRequest(request ResourceRequest) []ProviderHints {
	providers := make([]ProviderHints, 0)
	if request.CPUCores > 0 {
		providers = append(providers, ProviderHints{
			ProviderID:    "cpu-manager",
			ResourceClass: ResourceCPU,
			Hints:         inv.CPUHints(request.CPUCores),
		})
	}
	if request.MemoryBytes > 0 {
		providers = append(providers, ProviderHints{
			ProviderID:    "memory-manager",
			ResourceClass: ResourceMemory,
			Hints:         inv.MemoryHints(request.MemoryBytes),
		})
	}
	sizes := make([]int64, 0, len(request.HugePages))
	for size := range request.HugePages {
		sizes = append(sizes, size)
	}
	sort.Slice(sizes, func(i, j int) bool { return sizes[i] < sizes[j] })
	for _, size := range sizes {
		count := request.HugePages[size]
		providers = append(providers, ProviderHints{
			ProviderID:    fmt.Sprintf("hugepages-%d", size),
			ResourceClass: ResourceHugePages,
			Hints:         inv.HugePageHints(size, count),
		})
	}
	for _, deviceRequest := range request.PCIDevices {
		if deviceRequest.Count <= 0 {
			continue
		}
		providers = append(providers, ProviderHints{
			ProviderID:    string(deviceRequest.Class) + "-device-provider",
			ResourceClass: deviceRequest.Class,
			Hints:         inv.PCIeHints(deviceRequest.Class, deviceRequest.Count),
		})
	}
	return providers
}

// StaticHintProviders converts explicit hint sets into HintProviders.
func StaticHintProviders(sets ...ProviderHints) []HintProvider {
	providers := make([]HintProvider, 0, len(sets))
	for _, set := range sets {
		providers = append(providers, StaticHintProvider{
			ID:       set.ProviderID,
			Class:    set.ResourceClass,
			HintList: append([]Hint(nil), set.Hints...),
		})
	}
	return providers
}
