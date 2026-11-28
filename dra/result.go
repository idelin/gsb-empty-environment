package dra

import "sort"

func buildResult(inv *inventory, claim *compiledClaim, sol *solution) *AllocationResult {
	result := &AllocationResult{
		Claim:              claim.name,
		Node:               sol.node,
		Requests:           make([]RequestAllocation, 0, len(claim.requests)),
		Fragmentation:      sol.score.fragmentation,
		FragmentedCounters: make([]CounterRef, 0, len(sol.fragmented)),
	}
	for _, ck := range sol.fragmented {
		result.FragmentedCounters = append(result.FragmentedCounters, inv.counters[ck].ref)
	}

	totalUsage := make(map[counterKey]int64)
	for i := range claim.requests {
		req := &claim.requests[i]
		ch := &sol.choices[i]
		allocation := RequestAllocation{
			Request:     req.name,
			SubRequest:  ch.altName,
			AdminAccess: req.admin,
			Devices:     make([]AllocatedDevice, 0, len(ch.devices)),
		}
		requestUsage := make(map[counterKey]int64)
		for _, dev := range ch.devices {
			allocated := AllocatedDevice{DeviceRef: dev.ref}
			if !req.admin {
				for _, ck := range dev.consumeIn {
					amount := dev.consumes[ck]
					allocated.Counters = append(allocated.Counters, CounterConsumption{
						Pool:    ck.pool,
						Slice:   ck.slice,
						Counter: ck.counter,
						Amount:  amount,
					})
					requestUsage[ck] += amount
					totalUsage[ck] += amount
				}
			}
			allocation.Devices = append(allocation.Devices, allocated)
		}
		sort.Slice(allocation.Devices, func(a, b int) bool {
			return deviceRefLess(allocation.Devices[a].DeviceRef, allocation.Devices[b].DeviceRef)
		})
		allocation.SharedCounters = usageList(inv, sol.remaining, requestUsage)
		result.Requests = append(result.Requests, allocation)
	}
	result.SharedCounters = usageList(inv, sol.remaining, totalUsage)
	return result
}

func usageList(inv *inventory, remaining map[counterKey]int64, usage map[counterKey]int64) []CounterUsage {
	if len(usage) == 0 {
		return nil
	}
	keys := make([]counterKey, 0, len(usage))
	for ck, amount := range usage {
		if amount != 0 {
			keys = append(keys, ck)
		}
	}
	sort.Slice(keys, func(i, j int) bool { return counterKeyLess(keys[i], keys[j]) })
	out := make([]CounterUsage, 0, len(keys))
	for _, ck := range keys {
		ci := inv.counters[ck]
		out = append(out, CounterUsage{
			CounterRef:       ci.ref,
			Capacity:         ci.capacity,
			ExistingConsumed: ci.existing,
			ConsumedByClaim:  usage[ck],
			Remaining:        remaining[ck],
		})
	}
	return out
}
