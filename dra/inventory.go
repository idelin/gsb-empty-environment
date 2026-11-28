package dra

import (
	"fmt"
	"sort"
)

type deviceKey struct {
	pool   string
	device string
}

type counterKey struct {
	pool    string
	slice   string
	counter string
}

type deviceInfo struct {
	ref       DeviceRef
	key       deviceKey
	attrs     map[string]Attribute
	capacity  map[string]int64
	consumes  map[counterKey]int64
	consumeIn []counterKey
}

type counterInfo struct {
	ref       CounterRef
	capacity  int64
	existing  int64
	remaining int64
}

type inventory struct {
	name         string
	devices      []*deviceInfo
	byKey        map[deviceKey]*deviceInfo
	counters     map[counterKey]*counterInfo
	counterOrder []counterKey
	used         map[deviceKey]bool
}

func buildInventories(nodes []Node) (map[string]*inventory, []string, error) {
	invs := make(map[string]*inventory, len(nodes))
	names := make([]string, 0, len(nodes))
	for _, node := range nodes {
		if node.Name == "" {
			return nil, nil, invalid("node with empty name")
		}
		if _, exists := invs[node.Name]; exists {
			return nil, nil, invalid("duplicate node %q", node.Name)
		}
		inv, err := buildInventory(node)
		if err != nil {
			return nil, nil, err
		}
		invs[node.Name] = inv
		names = append(names, node.Name)
	}
	sort.Strings(names)
	return invs, names, nil
}

func buildInventory(node Node) (*inventory, error) {
	inv := &inventory{
		name:     node.Name,
		byKey:    make(map[deviceKey]*deviceInfo),
		counters: make(map[counterKey]*counterInfo),
		used:     make(map[deviceKey]bool),
	}

	sliceNames := make(map[sliceNameKey]bool)
	for i := range node.Slices {
		slice := &node.Slices[i]
		if slice.Pool == "" {
			return nil, invalid("node %q: slice %d has empty pool", node.Name, i)
		}
		if slice.Node != "" && slice.Node != node.Name {
			return nil, invalid("node %q: slice %q belongs to node %q", node.Name, slice.DisplayName(), slice.Node)
		}

		sliceName, err := uniqueSliceName(sliceNames, slice.Pool, slice.Name)
		if err != nil {
			return nil, invalid("node %q: %v", node.Name, err)
		}

		for counter, capacity := range slice.SharedCounters {
			if counter == "" {
				return nil, invalid("node %q: slice %q has an empty counter name", node.Name, sliceName)
			}
			if capacity < 0 {
				return nil, invalid("node %q: slice %q counter %q has negative capacity %d", node.Name, sliceName, counter, capacity)
			}
			key := counterKey{pool: slice.Pool, slice: sliceName, counter: counter}
			inv.counters[key] = &counterInfo{
				ref: CounterRef{
					Node:    node.Name,
					Pool:    slice.Pool,
					Slice:   sliceName,
					Counter: counter,
				},
				capacity:  capacity,
				remaining: capacity,
			}
		}

		for j := range slice.Devices {
			dev := &slice.Devices[j]
			if dev.Name == "" {
				return nil, invalid("node %q: slice %q: device with empty name", node.Name, sliceName)
			}
			key := deviceKey{pool: slice.Pool, device: dev.Name}
			if _, exists := inv.byKey[key]; exists {
				return nil, invalid("node %q: duplicate device %q in pool %q", node.Name, dev.Name, slice.Pool)
			}

			attrs := make(map[string]Attribute, len(dev.Attributes))
			for name, attr := range dev.Attributes {
				if name == "" {
					return nil, invalid("node %q: device %q has an empty attribute name", node.Name, dev.Name)
				}
				if err := validateAttribute(attr); err != nil {
					return nil, fmt.Errorf("%w: node %q: device %q attribute %q: %w", ErrInvalidInput, node.Name, dev.Name, name, err)
				}
				attrs[name] = attr
			}

			capacity := make(map[string]int64, len(dev.Capacity))
			for name, value := range dev.Capacity {
				if name == "" {
					return nil, invalid("node %q: device %q has an empty capacity name", node.Name, dev.Name)
				}
				if value < 0 {
					return nil, invalid("node %q: device %q capacity %q is negative (%d)", node.Name, dev.Name, name, value)
				}
				capacity[name] = value
			}

			consumes := make(map[counterKey]int64, len(dev.ConsumesCounters))
			var consumeIn []counterKey
			for counter, amount := range dev.ConsumesCounters {
				if counter == "" {
					return nil, invalid("node %q: device %q has an empty consumed counter name", node.Name, dev.Name)
				}
				if amount <= 0 {
					return nil, invalid("node %q: device %q counter %q must consume a positive amount, got %d", node.Name, dev.Name, counter, amount)
				}
				ck := counterKey{pool: slice.Pool, slice: sliceName, counter: counter}
				if _, exists := inv.counters[ck]; !exists {
					return nil, invalid("node %q: device %q consumes unknown counter %q in slice %q", node.Name, dev.Name, counter, sliceName)
				}
				consumes[ck] = amount
				consumeIn = append(consumeIn, ck)
			}
			sort.Slice(consumeIn, func(a, b int) bool {
				return counterKeyLess(consumeIn[a], consumeIn[b])
			})

			info := &deviceInfo{
				ref: DeviceRef{
					Node:   node.Name,
					Pool:   slice.Pool,
					Slice:  sliceName,
					Device: dev.Name,
				},
				key:       key,
				attrs:     attrs,
				capacity:  capacity,
				consumes:  consumes,
				consumeIn: consumeIn,
			}
			inv.devices = append(inv.devices, info)
			inv.byKey[key] = info
		}
	}

	sort.Slice(inv.devices, func(i, j int) bool {
		return deviceRefLess(inv.devices[i].ref, inv.devices[j].ref)
	})
	inv.counterOrder = make([]counterKey, 0, len(inv.counters))
	for key := range inv.counters {
		inv.counterOrder = append(inv.counterOrder, key)
	}
	sort.Slice(inv.counterOrder, func(i, j int) bool {
		return counterKeyLess(inv.counterOrder[i], inv.counterOrder[j])
	})
	return inv, nil
}

type sliceNameKey struct {
	pool string
	name string
}

func uniqueSliceName(used map[sliceNameKey]bool, pool, name string) (string, error) {
	if name != "" {
		key := sliceNameKey{pool: pool, name: name}
		if used[key] {
			return "", fmt.Errorf("duplicate slice name %q in pool %q", name, pool)
		}
		used[key] = true
		return name, nil
	}
	for i := 0; ; i++ {
		candidate := pool
		if i > 0 {
			candidate = fmt.Sprintf("%s#%d", pool, i+1)
		}
		key := sliceNameKey{pool: pool, name: candidate}
		if !used[key] {
			used[key] = true
			return candidate, nil
		}
	}
}

// DisplayName is used only in diagnostics.
func (s ResourceSlice) DisplayName() string {
	if s.Name != "" {
		return s.Name
	}
	return s.Pool
}

func validateAttribute(attr Attribute) error {
	switch attr.Kind {
	case KindString, KindInt, KindBool:
		return nil
	case KindSemver:
		if _, err := ParseSemver(attr.String); err != nil {
			return err
		}
		return nil
	default:
		return fmt.Errorf("unknown kind %q", attr.Kind)
	}
}

func deviceRefLess(a, b DeviceRef) bool {
	if a.Node != b.Node {
		return a.Node < b.Node
	}
	if a.Device != b.Device {
		return a.Device < b.Device
	}
	if a.Pool != b.Pool {
		return a.Pool < b.Pool
	}
	return a.Slice < b.Slice
}

func counterKeyLess(a, b counterKey) bool {
	if a.pool != b.pool {
		return a.pool < b.pool
	}
	if a.slice != b.slice {
		return a.slice < b.slice
	}
	return a.counter < b.counter
}

// applyExisting marks devices from existing non-admin allocations as used and
// removes their shared-counter consumption from the initial balances.
func applyExisting(invs map[string]*inventory, existing []ExistingAllocation) error {
	for _, alloc := range existing {
		if alloc.AdminAccess {
			continue
		}
		for _, ref := range alloc.Devices {
			if ref.Node == "" {
				ref.Node = alloc.Node
			}
			inv, info, err := resolveExisting(invs, ref)
			if err != nil {
				return err
			}
			if inv == nil {
				continue
			}
			if inv.used[info.key] {
				continue
			}
			inv.used[info.key] = true
			for _, ck := range info.consumeIn {
				amount := info.consumes[ck]
				ci := inv.counters[ck]
				if ci.remaining < amount {
					return invalid("existing allocation %q over-consumes counter %s/%s/%s on node %q: need %d, have %d",
						alloc.Claim, ck.pool, ck.slice, ck.counter, inv.name, amount, ci.remaining)
				}
				ci.remaining -= amount
				ci.existing += amount
			}
		}
	}
	return nil
}

func resolveExisting(invs map[string]*inventory, ref DeviceRef) (*inventory, *deviceInfo, error) {
	key := deviceKey{pool: ref.Pool, device: ref.Device}
	if ref.Pool == "" || ref.Device == "" {
		return nil, nil, invalid("existing device reference has empty pool or device name")
	}
	if ref.Node != "" {
		inv := invs[ref.Node]
		if inv == nil {
			return nil, nil, nil
		}
		info := inv.byKey[key]
		if info == nil {
			return nil, nil, invalid("existing device %s/%s is not present on node %q", ref.Pool, ref.Device, ref.Node)
		}
		return inv, info, nil
	}

	type match struct {
		inv  *inventory
		info *deviceInfo
	}
	var matches []match
	for _, inv := range invs {
		if info := inv.byKey[key]; info != nil {
			matches = append(matches, match{inv: inv, info: info})
		}
	}
	if len(matches) == 0 {
		return nil, nil, nil
	}
	sort.Slice(matches, func(i, j int) bool { return matches[i].inv.name < matches[j].inv.name })
	if len(matches) > 1 {
		return nil, nil, invalid("existing device %s/%s is ambiguous across nodes %q and %q; set DeviceRef.Node",
			ref.Pool, ref.Device, matches[0].inv.name, matches[1].inv.name)
	}
	return matches[0].inv, matches[0].info, nil
}
