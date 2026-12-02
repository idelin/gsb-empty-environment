// Package topologymanager implements a dependency-free NUMA affinity
// coordinator for node resource managers.
//
// The package aggregates topology hints from CPU, memory, huge-page and PCIe
// hint providers, enumerates every Cartesian combination, merges masks with
// bitwise AND, and applies the none, best-effort, restricted and
// single-numa-node admission policies. It also provides an atomic exclusive
// resource ledger for container and InitContainer lifecycles.
package topologymanager

import (
	"fmt"
	"math/bits"
	"strconv"
	"strings"
)

// NUMANodeAffinity is a bitmask. Bit i is set when NUMA node i participates
// in the affinity. The package supports nodes 0..63; the required node
// topology tests use four nodes.
type NUMANodeAffinity uint64

// Mask is a concise alias for NUMANodeAffinity.
type Mask = NUMANodeAffinity

// MaskFromNodes builds a mask from NUMA node IDs. Duplicate IDs are ignored.
func MaskFromNodes(nodes ...int) (Mask, error) {
	var value uint64
	seen := make(map[int]struct{}, len(nodes))
	for _, node := range nodes {
		if node < 0 || node >= 64 {
			return 0, fmt.Errorf("NUMA node %d is outside supported range 0..63", node)
		}
		if _, ok := seen[node]; ok {
			continue
		}
		seen[node] = struct{}{}
		value |= uint64(1) << node
	}
	return Mask(value), nil
}

// MustMaskFromNodes builds a mask and panics if a node ID is invalid. It is
// intended for tests and static topology definitions.
func MustMaskFromNodes(nodes ...int) Mask {
	mask, err := MaskFromNodes(nodes...)
	if err != nil {
		panic(err)
	}
	return mask
}

// MaskFromUint64 converts a raw bitmask without validation.
func MaskFromUint64(value uint64) Mask {
	return Mask(value)
}

// Uint64 returns the raw bitmask.
func (m Mask) Uint64() uint64 {
	return uint64(m)
}

// Has reports whether node is present in the mask.
func (m Mask) Has(node int) bool {
	return node >= 0 && node < 64 && uint64(m)&(uint64(1)<<node) != 0
}

// Count returns the number of NUMA nodes in the mask.
func (m Mask) Count() int {
	return bits.OnesCount64(uint64(m))
}

// Nodes returns the sorted NUMA node IDs represented by the mask.
func (m Mask) Nodes() []int {
	nodes := make([]int, 0, m.Count())
	for node := 0; node < 64; node++ {
		if uint64(m)&(uint64(1)<<node) != 0 {
			nodes = append(nodes, node)
		}
	}
	return nodes
}

// IsZero reports whether the mask contains no NUMA node.
func (m Mask) IsZero() bool {
	return m == 0
}

// IsSingleNode reports whether exactly one NUMA node is selected.
func (m Mask) IsSingleNode() bool {
	return m.Count() == 1
}

// Intersect returns the common NUMA nodes of two provider hints.
func (m Mask) Intersect(other Mask) Mask {
	return m & other
}

// Union returns all NUMA nodes present in either mask.
func (m Mask) Union(other Mask) Mask {
	return m | other
}

// Contains reports whether every bit in other is also set in m.
func (m Mask) Contains(other Mask) bool {
	return m&other == other
}

// String renders the mask as a stable human-readable node list.
func (m Mask) String() string {
	nodes := m.Nodes()
	parts := make([]string, len(nodes))
	for i, node := range nodes {
		parts[i] = strconv.Itoa(node)
	}
	return "NUMA{" + strings.Join(parts, ",") + "}"
}

// ParseMask parses decimal, 0b binary, 0o octal and 0x hexadecimal masks.
func ParseMask(text string) (Mask, error) {
	text = strings.TrimSpace(text)
	if text == "" {
		return 0, fmt.Errorf("empty NUMA affinity mask")
	}
	base := 10
	switch {
	case strings.HasPrefix(text, "0b") || strings.HasPrefix(text, "0B"):
		base = 2
		text = text[2:]
	case strings.HasPrefix(text, "0o") || strings.HasPrefix(text, "0O"):
		base = 8
		text = text[2:]
	case strings.HasPrefix(text, "0x") || strings.HasPrefix(text, "0X"):
		base = 16
		text = text[2:]
	}
	value, err := strconv.ParseUint(text, base, 64)
	if err != nil {
		return 0, fmt.Errorf("parse NUMA affinity mask %q: %w", text, err)
	}
	return Mask(value), nil
}
