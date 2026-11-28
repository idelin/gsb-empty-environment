package dra

import (
	"errors"
	"reflect"
	"testing"
)

func mustSolve(t *testing.T, nodes []Node, claim *ResourceClaim, existing []ExistingAllocation) *AllocationResult {
	t.Helper()
	result, err := Solve(nodes, claim, existing)
	if err != nil {
		t.Fatalf("Solve() error: %v", err)
	}
	return result
}

func requestResult(t *testing.T, result *AllocationResult, name string) RequestAllocation {
	t.Helper()
	for _, req := range result.Requests {
		if req.Request == name {
			return req
		}
	}
	t.Fatalf("request %q not found in result", name)
	return RequestAllocation{}
}

func deviceNames(allocation RequestAllocation) []string {
	names := make([]string, 0, len(allocation.Devices))
	for _, dev := range allocation.Devices {
		names = append(names, dev.Device)
	}
	return names
}

func counterUsage(t *testing.T, result *AllocationResult, pool, counter string) CounterUsage {
	t.Helper()
	for _, usage := range result.SharedCounters {
		if usage.Pool == pool && usage.Counter == counter {
			return usage
		}
	}
	t.Fatalf("counter %s/%s not found in result: %+v", pool, counter, result.SharedCounters)
	return CounterUsage{}
}

func role(name string) map[string]Attribute {
	return map[string]Attribute{"role": StringAttr(name)}
}

func TestFirstAvailableFallback(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Name: "gpu",
			Pool: "gpu-pool",
			Devices: []Device{
				{Name: "gpu-a100", Attributes: map[string]Attribute{"model": StringAttr("A100")}},
				{Name: "gpu-h100", Attributes: map[string]Attribute{"model": StringAttr("H100")}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "fallback",
		Requests: []Request{
			{Name: "primary", Count: 1, Selectors: []string{`model == "A100"`}},
			{Name: "secondary", FirstAvailable: []SubRequest{
				{Name: "need-a100", Count: 1, Selectors: []string{`model == "A100"`}},
				{Name: "need-h100", Count: 1, Selectors: []string{`model == "H100"`}},
			}},
		},
	}

	result := mustSolve(t, []Node{node}, claim, nil)
	primary := requestResult(t, result, "primary")
	if got, want := deviceNames(primary), []string{"gpu-a100"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("primary devices = %v, want %v", got, want)
	}
	secondary := requestResult(t, result, "secondary")
	if secondary.SubRequest != "need-h100" {
		t.Fatalf("secondary subrequest = %q, want need-h100", secondary.SubRequest)
	}
	if got, want := deviceNames(secondary), []string{"gpu-h100"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("secondary devices = %v, want %v", got, want)
	}
	if result.Fragmentation != 0 {
		t.Fatalf("fragmentation = %d, want 0", result.Fragmentation)
	}
}

func TestFirstAvailablePrefersEarlierAlternative(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool: "gpu",
			Devices: []Device{
				{Name: "gpu-a100", Attributes: map[string]Attribute{"model": StringAttr("A100")}},
				{Name: "gpu-h100", Attributes: map[string]Attribute{"model": StringAttr("H100")}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "prefer",
		Requests: []Request{{
			Name: "gpu",
			FirstAvailable: []SubRequest{
				{Name: "a100", Count: 1, Selectors: []string{`model == "A100"`}},
				{Name: "h100", Count: 1, Selectors: []string{`model == "H100"`}},
			},
		}},
	}
	result := mustSolve(t, []Node{node}, claim, nil)
	got := requestResult(t, result, "gpu")
	if got.SubRequest != "a100" {
		t.Fatalf("subrequest = %q, want a100", got.SubRequest)
	}
	if names := deviceNames(got); !reflect.DeepEqual(names, []string{"gpu-a100"}) {
		t.Fatalf("devices = %v, want [gpu-a100]", names)
	}
}

func TestFirstAvailablePreferenceBeatsFragmentation(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool:           "gpu",
			SharedCounters: map[string]int64{"compute": 7},
			Devices: []Device{
				{Name: "alt0-device", Attributes: map[string]Attribute{"kind": StringAttr("alt0")}, ConsumesCounters: map[string]int64{"compute": 3}},
				{Name: "alt1-device", Attributes: map[string]Attribute{"kind": StringAttr("alt1")}, ConsumesCounters: map[string]int64{"compute": 7}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "prefer-over-pack",
		Requests: []Request{{
			Name: "gpu",
			FirstAvailable: []SubRequest{
				{Name: "alt0", Count: 1, Selectors: []string{`kind == "alt0"`}},
				{Name: "alt1", Count: 1, Selectors: []string{`kind == "alt1"`}},
			},
		}},
	}
	result := mustSolve(t, []Node{node}, claim, nil)
	req := requestResult(t, result, "gpu")
	if req.SubRequest != "alt0" {
		t.Fatalf("subrequest = %q, want alt0 even though it leaves fragmentation", req.SubRequest)
	}
	if names := deviceNames(req); !reflect.DeepEqual(names, []string{"alt0-device"}) {
		t.Fatalf("devices = %v, want [alt0-device]", names)
	}
	if result.Fragmentation != 1 {
		t.Fatalf("fragmentation = %d, want 1", result.Fragmentation)
	}
}

func TestFirstAvailableFallsBackAfterConstraintFailure(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool: "gpu",
			Devices: []Device{
				{Name: "gpu-a", Attributes: map[string]Attribute{
					"role": StringAttr("a"), "nvlink": StringAttr("nvl0"),
				}},
				{Name: "gpu-b-a100", Attributes: map[string]Attribute{
					"model": StringAttr("A100"), "nvlink": StringAttr("nvl1"),
				}},
				{Name: "gpu-b-h100", Attributes: map[string]Attribute{
					"model": StringAttr("H100"), "nvlink": StringAttr("nvl0"),
				}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "constraint-fallback",
		Requests: []Request{
			{Name: "a", Count: 1, Selectors: []string{`role == "a"`}},
			{Name: "b", FirstAvailable: []SubRequest{
				{Name: "a100", Count: 1, Selectors: []string{`model == "A100"`}},
				{Name: "h100", Count: 1, Selectors: []string{`model == "H100"`}},
			}},
		},
		Constraints: []Constraint{{
			Requests: []string{"a", "b"}, MatchAttribute: "nvlink",
		}},
	}

	result := mustSolve(t, []Node{node}, claim, nil)
	b := requestResult(t, result, "b")
	if b.SubRequest != "h100" {
		t.Fatalf("b subrequest = %q, want h100", b.SubRequest)
	}
	if names := deviceNames(b); !reflect.DeepEqual(names, []string{"gpu-b-h100"}) {
		t.Fatalf("b devices = %v, want [gpu-b-h100]", names)
	}
}

func TestFirstAvailableExploresAllDevicesWithinEarlierAlternative(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool: "gpu",
			Devices: []Device{
				{Name: "gpu-a", Attributes: map[string]Attribute{
					"role": StringAttr("a"), "nvlink": StringAttr("nvl0"),
				}},
				{Name: "a100-bad", Attributes: map[string]Attribute{
					"model": StringAttr("A100"), "nvlink": StringAttr("nvl1"),
				}},
				{Name: "a100-good", Attributes: map[string]Attribute{
					"model": StringAttr("A100"), "nvlink": StringAttr("nvl0"),
				}},
				{Name: "h100", Attributes: map[string]Attribute{
					"model": StringAttr("H100"), "nvlink": StringAttr("nvl0"),
				}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "within-alternative",
		Requests: []Request{
			{Name: "a", Count: 1, Selectors: []string{`role == "a"`}},
			{Name: "b", FirstAvailable: []SubRequest{
				{Name: "a100", Count: 1, Selectors: []string{`model == "A100"`}},
				{Name: "h100", Count: 1, Selectors: []string{`model == "H100"`}},
			}},
		},
		Constraints: []Constraint{{Requests: []string{"a", "b"}, MatchAttribute: "nvlink"}},
	}
	result := mustSolve(t, []Node{node}, claim, nil)
	b := requestResult(t, result, "b")
	if b.SubRequest != "a100" {
		t.Fatalf("subrequest = %q, want a100; alt0 is satisfiable via a100-good", b.SubRequest)
	}
	if names := deviceNames(b); !reflect.DeepEqual(names, []string{"a100-good"}) {
		t.Fatalf("devices = %v, want [a100-good]", names)
	}
}

func TestMatchAndDistinctBacktracking(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool: "gpu",
			Devices: []Device{
				{Name: "gpu0", Attributes: map[string]Attribute{
					"role": StringAttr("a"), "nvlink": StringAttr("nvl0"), "card": StringAttr("c0"),
				}},
				{Name: "gpu1", Attributes: map[string]Attribute{
					"role": StringAttr("a"), "nvlink": StringAttr("nvl1"), "card": StringAttr("c1"),
				}},
				{Name: "gpu2", Attributes: map[string]Attribute{
					"role": StringAttr("b"), "nvlink": StringAttr("nvl1"), "card": StringAttr("c2"),
				}},
				{Name: "gpu3", Attributes: map[string]Attribute{
					"role": StringAttr("c"), "nvlink": StringAttr("nvl1"), "card": StringAttr("c1"),
				}},
				{Name: "gpu4", Attributes: map[string]Attribute{
					"role": StringAttr("c"), "nvlink": StringAttr("nvl0"), "card": StringAttr("c0"),
				}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "topology",
		Requests: []Request{
			{Name: "a", Count: 1, Selectors: []string{`role == "a"`}},
			{Name: "b", Count: 1, Selectors: []string{`role == "b"`}},
			{Name: "c", Count: 1, Selectors: []string{`role == "c"`}},
		},
		Constraints: []Constraint{
			{Requests: []string{"a", "b"}, MatchAttribute: "nvlink"},
			{Requests: []string{"a", "b", "c"}, DistinctAttribute: "card"},
		},
	}

	result := mustSolve(t, []Node{node}, claim, nil)
	if names := deviceNames(requestResult(t, result, "a")); !reflect.DeepEqual(names, []string{"gpu1"}) {
		t.Fatalf("a devices = %v, want [gpu1] (greedy gpu0 has no matching NVLink peer)", names)
	}
	if names := deviceNames(requestResult(t, result, "b")); !reflect.DeepEqual(names, []string{"gpu2"}) {
		t.Fatalf("b devices = %v, want [gpu2]", names)
	}
	if names := deviceNames(requestResult(t, result, "c")); !reflect.DeepEqual(names, []string{"gpu4"}) {
		t.Fatalf("c devices = %v, want [gpu4] (gpu3 shares card c1 with a)", names)
	}
}

func TestSharedCounterRollback(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool:           "card0",
			SharedCounters: map[string]int64{"compute": 7},
			Devices: []Device{
				{Name: "gpu-a0", Attributes: role("a"), ConsumesCounters: map[string]int64{"compute": 5}},
				{Name: "gpu-a1", Attributes: role("a"), ConsumesCounters: map[string]int64{"compute": 1}},
				{Name: "gpu-b0", Attributes: role("b"), ConsumesCounters: map[string]int64{"compute": 3}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "counters",
		Requests: []Request{
			{Name: "a", Count: 1, Selectors: []string{`role == "a"`}},
			{Name: "b", Count: 1, Selectors: []string{`role == "b"`}},
		},
	}

	result := mustSolve(t, []Node{node}, claim, nil)
	if names := deviceNames(requestResult(t, result, "a")); !reflect.DeepEqual(names, []string{"gpu-a1"}) {
		t.Fatalf("a devices = %v, want [gpu-a1] after rolling back gpu-a0", names)
	}
	if names := deviceNames(requestResult(t, result, "b")); !reflect.DeepEqual(names, []string{"gpu-b0"}) {
		t.Fatalf("b devices = %v, want [gpu-b0]", names)
	}
	usage := counterUsage(t, result, "card0", "compute")
	if usage.Capacity != 7 || usage.ConsumedByClaim != 4 || usage.Remaining != 3 || usage.ExistingConsumed != 0 {
		t.Fatalf("counter usage = %+v, want capacity=7 consumed=4 remaining=3 existing=0", usage)
	}
	if result.Fragmentation != 1 || len(result.FragmentedCounters) != 1 {
		t.Fatalf("fragmentation = %d, fragmented = %v; want one partial pool", result.Fragmentation, result.FragmentedCounters)
	}
}

func TestFragmentationBeatsLexicographicDevices(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{
			{
				Name:           "card0-slice",
				Pool:           "card0",
				SharedCounters: map[string]int64{"compute": 7},
				Devices: []Device{
					{Name: "z0", ConsumesCounters: map[string]int64{"compute": 3}},
					{Name: "z1", ConsumesCounters: map[string]int64{"compute": 4}},
				},
			},
			{
				Name:           "card1-slice",
				Pool:           "card1",
				SharedCounters: map[string]int64{"compute": 7},
				Devices: []Device{
					{Name: "a0", ConsumesCounters: map[string]int64{"compute": 3}},
				},
			},
		},
	}
	claim := &ResourceClaim{
		Name: "pack",
		Requests: []Request{
			{Name: "first", Count: 1},
			{Name: "second", Count: 1},
		},
	}

	result := mustSolve(t, []Node{node}, claim, nil)
	first := deviceNames(requestResult(t, result, "first"))
	second := deviceNames(requestResult(t, result, "second"))
	all := append(append([]string{}, first...), second...)
	if !reflect.DeepEqual(all, []string{"z0", "z1"}) {
		t.Fatalf("devices = %v, want [z0 z1] to fill one card", all)
	}
	if result.Fragmentation != 0 || len(result.FragmentedCounters) != 0 {
		t.Fatalf("fragmentation = %d, fragmented = %v; want 0", result.Fragmentation, result.FragmentedCounters)
	}
	usage := counterUsage(t, result, "card0", "compute")
	if usage.ConsumedByClaim != 7 || usage.Remaining != 0 {
		t.Fatalf("card0 usage = %+v, want consumed=7 remaining=0", usage)
	}
}

func TestExistingAllocationBlocksAndConsumes(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool:           "gpu",
			SharedCounters: map[string]int64{"compute": 7},
			Devices: []Device{
				{Name: "existing", ConsumesCounters: map[string]int64{"compute": 3}},
				{Name: "free", ConsumesCounters: map[string]int64{"compute": 2}},
			},
		}},
	}
	existing := []ExistingAllocation{{
		Claim:   "other",
		Node:    "n1",
		Devices: []DeviceRef{{Pool: "gpu", Device: "existing"}},
	}}
	claim := &ResourceClaim{Name: "blocked", Requests: []Request{{Name: "one", Count: 2}}}
	if _, err := Solve([]Node{node}, claim, existing); !errors.Is(err, ErrUnsatisfiable) {
		t.Fatalf("Solve() error = %v, want ErrUnsatisfiable", err)
	}

	claim = &ResourceClaim{Name: "one-free", Requests: []Request{{Name: "one", Count: 1}}}
	result := mustSolve(t, []Node{node}, claim, existing)
	if names := deviceNames(requestResult(t, result, "one")); !reflect.DeepEqual(names, []string{"free"}) {
		t.Fatalf("devices = %v, want [free]", names)
	}
	usage := counterUsage(t, result, "gpu", "compute")
	if usage.ExistingConsumed != 3 || usage.ConsumedByClaim != 2 || usage.Remaining != 2 {
		t.Fatalf("usage = %+v, want existing=3 consumed=2 remaining=2", usage)
	}
}

func TestAdminExistingAllocationIsIgnored(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool:           "gpu",
			SharedCounters: map[string]int64{"compute": 7},
			Devices: []Device{
				{Name: "existing", ConsumesCounters: map[string]int64{"compute": 3}},
				{Name: "free", ConsumesCounters: map[string]int64{"compute": 2}},
			},
		}},
	}
	existing := []ExistingAllocation{{
		Claim:       "monitor",
		Node:        "n1",
		AdminAccess: true,
		Devices:     []DeviceRef{{Pool: "gpu", Device: "existing"}},
	}}
	claim := &ResourceClaim{Name: "all", Requests: []Request{{Name: "all", Count: 2}}}
	result := mustSolve(t, []Node{node}, claim, existing)
	names := deviceNames(requestResult(t, result, "all"))
	if !reflect.DeepEqual(names, []string{"existing", "free"}) {
		t.Fatalf("devices = %v, want [existing free]", names)
	}
	usage := counterUsage(t, result, "gpu", "compute")
	if usage.ExistingConsumed != 0 || usage.ConsumedByClaim != 5 || usage.Remaining != 2 {
		t.Fatalf("usage = %+v, want existing=0 consumed=5 remaining=2", usage)
	}
}

func TestAdminAccessPenetratesExistingWithoutBlocking(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool:           "gpu",
			SharedCounters: map[string]int64{"slots": 2},
			Devices: []Device{
				{Name: "gpu0", Attributes: map[string]Attribute{"model": StringAttr("A100")}, ConsumesCounters: map[string]int64{"slots": 1}},
				{Name: "gpu1", Attributes: map[string]Attribute{"model": StringAttr("A100")}, ConsumesCounters: map[string]int64{"slots": 1}},
			},
		}},
	}
	existing := []ExistingAllocation{{
		Claim:   "other",
		Node:    "n1",
		Devices: []DeviceRef{{Pool: "gpu", Device: "gpu0"}},
	}}
	claim := &ResourceClaim{
		Name: "diag",
		Requests: []Request{
			{Name: "inspect", AdminAccess: true, Count: 1, Selectors: []string{`model == "A100"`}},
			{Name: "work", Count: 1, Selectors: []string{`model == "A100"`}},
		},
	}
	result := mustSolve(t, []Node{node}, claim, existing)
	inspect := requestResult(t, result, "inspect")
	if !inspect.AdminAccess {
		t.Fatal("inspect allocation is not marked AdminAccess")
	}
	if names := deviceNames(inspect); !reflect.DeepEqual(names, []string{"gpu0"}) {
		t.Fatalf("inspect devices = %v, want [gpu0] even though it belongs to another claim", names)
	}
	if len(inspect.Devices[0].Counters) != 0 {
		t.Fatalf("admin device counters = %v, want none", inspect.Devices[0].Counters)
	}
	if names := deviceNames(requestResult(t, result, "work")); !reflect.DeepEqual(names, []string{"gpu1"}) {
		t.Fatalf("work devices = %v, want [gpu1]", names)
	}
	usage := counterUsage(t, result, "gpu", "slots")
	if usage.ExistingConsumed != 1 || usage.ConsumedByClaim != 1 || usage.Remaining != 0 {
		t.Fatalf("usage = %+v, want existing=1 consumed=1 remaining=0", usage)
	}
}

func TestAdminRequestCanReuseNormalRequestDevice(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool:           "gpu",
			SharedCounters: map[string]int64{"slots": 1},
			Devices: []Device{{
				Name:             "gpu0",
				Attributes:       map[string]Attribute{"id": StringAttr("gpu0")},
				ConsumesCounters: map[string]int64{"slots": 1},
			}},
		}},
	}
	claim := &ResourceClaim{
		Name: "reuse",
		Requests: []Request{
			{Name: "work", Count: 1, Selectors: []string{`id == "gpu0"`}},
			{Name: "inspect", AdminAccess: true, Count: 1, Selectors: []string{`id == "gpu0"`}},
		},
	}
	result := mustSolve(t, []Node{node}, claim, nil)
	if names := deviceNames(requestResult(t, result, "work")); !reflect.DeepEqual(names, []string{"gpu0"}) {
		t.Fatalf("work devices = %v, want [gpu0]", names)
	}
	if names := deviceNames(requestResult(t, result, "inspect")); !reflect.DeepEqual(names, []string{"gpu0"}) {
		t.Fatalf("inspect devices = %v, want [gpu0]", names)
	}
	usage := counterUsage(t, result, "gpu", "slots")
	if usage.ConsumedByClaim != 1 || usage.Remaining != 0 {
		t.Fatalf("usage = %+v, want consumed=1 remaining=0 (admin must not charge)", usage)
	}
}

func TestAdminDoesNotBlockLaterNormalRequest(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool:           "gpu",
			SharedCounters: map[string]int64{"slots": 1},
			Devices: []Device{{
				Name:             "gpu0",
				Attributes:       map[string]Attribute{"id": StringAttr("gpu0")},
				ConsumesCounters: map[string]int64{"slots": 1},
			}},
		}},
	}
	claim := &ResourceClaim{
		Name: "admin-first",
		Requests: []Request{
			{Name: "inspect", AdminAccess: true, Count: 1, Selectors: []string{`id == "gpu0"`}},
			{Name: "work", Count: 1, Selectors: []string{`id == "gpu0"`}},
		},
	}
	result := mustSolve(t, []Node{node}, claim, nil)
	if names := deviceNames(requestResult(t, result, "inspect")); !reflect.DeepEqual(names, []string{"gpu0"}) {
		t.Fatalf("inspect devices = %v, want [gpu0]", names)
	}
	if names := deviceNames(requestResult(t, result, "work")); !reflect.DeepEqual(names, []string{"gpu0"}) {
		t.Fatalf("work devices = %v, want [gpu0]; admin must not reserve it", names)
	}
	usage := counterUsage(t, result, "gpu", "slots")
	if usage.ConsumedByClaim != 1 || usage.Remaining != 0 {
		t.Fatalf("usage = %+v, want consumed=1 remaining=0 (admin-first must not block)", usage)
	}
}

func TestMultiCounterRollback(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool: "gpu",
			SharedCounters: map[string]int64{
				"compute":   7,
				"bandwidth": 10,
			},
			Devices: []Device{
				{Name: "gpu-a0", Attributes: role("a"), ConsumesCounters: map[string]int64{"compute": 5, "bandwidth": 9}},
				{Name: "gpu-a1", Attributes: role("a"), ConsumesCounters: map[string]int64{"compute": 1, "bandwidth": 2}},
				{Name: "gpu-b0", Attributes: role("b"), ConsumesCounters: map[string]int64{"compute": 3, "bandwidth": 2}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "multi-counter",
		Requests: []Request{
			{Name: "a", Count: 1, Selectors: []string{`role == "a"`}},
			{Name: "b", Count: 1, Selectors: []string{`role == "b"`}},
		},
	}
	result := mustSolve(t, []Node{node}, claim, nil)
	a := requestResult(t, result, "a")
	if names := deviceNames(a); !reflect.DeepEqual(names, []string{"gpu-a1"}) {
		t.Fatalf("a devices = %v, want [gpu-a1] after multi-counter rollback", names)
	}
	if len(a.Devices) != 1 || len(a.Devices[0].Counters) != 2 {
		t.Fatalf("a device counter detail = %+v, want two counters", a.Devices)
	}
	if len(a.SharedCounters) != 2 {
		t.Fatalf("a request counter usage = %+v, want two counters", a.SharedCounters)
	}
	compute := counterUsage(t, result, "gpu", "compute")
	if compute.ConsumedByClaim != 4 || compute.Remaining != 3 {
		t.Fatalf("compute usage = %+v, want consumed=4 remaining=3", compute)
	}
	bandwidth := counterUsage(t, result, "gpu", "bandwidth")
	if bandwidth.ConsumedByClaim != 4 || bandwidth.Remaining != 6 {
		t.Fatalf("bandwidth usage = %+v, want consumed=4 remaining=6", bandwidth)
	}
}

func TestDistinctAttributeWithinOneRequest(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool: "gpu",
			Devices: []Device{
				{Name: "gpu0", Attributes: map[string]Attribute{"card": StringAttr("c0")}},
				{Name: "gpu1", Attributes: map[string]Attribute{"card": StringAttr("c0")}},
				{Name: "gpu2", Attributes: map[string]Attribute{"card": StringAttr("c1")}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "distinct-in-request",
		Requests: []Request{{
			Name: "two", Count: 2,
		}},
		Constraints: []Constraint{{
			Requests: []string{"two"}, DistinctAttribute: "card",
		}},
	}
	result := mustSolve(t, []Node{node}, claim, nil)
	if names := deviceNames(requestResult(t, result, "two")); !reflect.DeepEqual(names, []string{"gpu0", "gpu2"}) {
		t.Fatalf("devices = %v, want devices from different cards", names)
	}
}

func TestAllMode(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool: "gpu",
			Devices: []Device{
				{Name: "a100-0", Attributes: map[string]Attribute{"model": StringAttr("A100")}},
				{Name: "a100-1", Attributes: map[string]Attribute{"model": StringAttr("A100")}},
				{Name: "a100-2", Attributes: map[string]Attribute{"model": StringAttr("A100")}},
				{Name: "h100-0", Attributes: map[string]Attribute{"model": StringAttr("H100")}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "all-a100",
		Requests: []Request{{
			Name:           "all",
			AllocationMode: All,
			Selectors:      []string{`model == "A100"`},
		}},
	}
	result := mustSolve(t, []Node{node}, claim, nil)
	if names := deviceNames(requestResult(t, result, "all")); !reflect.DeepEqual(names, []string{"a100-0", "a100-1", "a100-2"}) {
		t.Fatalf("all devices = %v", names)
	}

	existing := []ExistingAllocation{{
		Claim:   "other",
		Node:    "n1",
		Devices: []DeviceRef{{Pool: "gpu", Device: "a100-1"}},
	}}
	result = mustSolve(t, []Node{node}, claim, existing)
	if names := deviceNames(requestResult(t, result, "all")); !reflect.DeepEqual(names, []string{"a100-0", "a100-2"}) {
		t.Fatalf("all devices with existing = %v, want remaining A100s", names)
	}
}

func TestAllModeWithNoMatchesIsUnsatisfiable(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool:    "gpu",
			Devices: []Device{{Name: "h100", Attributes: map[string]Attribute{"model": StringAttr("H100")}}},
		}},
	}
	claim := &ResourceClaim{
		Name: "none",
		Requests: []Request{{
			Name:           "all",
			AllocationMode: All,
			Selectors:      []string{`model == "A100"`},
		}},
	}
	if _, err := Solve([]Node{node}, claim, nil); !errors.Is(err, ErrUnsatisfiable) {
		t.Fatalf("Solve() error = %v, want ErrUnsatisfiable", err)
	}
}

func TestAllModeCombinedCounterOverflowIsUnsatisfiable(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool:           "gpu",
			SharedCounters: map[string]int64{"compute": 7},
			Devices: []Device{
				{Name: "gpu0", ConsumesCounters: map[string]int64{"compute": 4}},
				{Name: "gpu1", ConsumesCounters: map[string]int64{"compute": 4}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "all-overflow",
		Requests: []Request{{
			Name:           "all",
			AllocationMode: All,
		}},
	}
	if _, err := Solve([]Node{node}, claim, nil); !errors.Is(err, ErrUnsatisfiable) {
		t.Fatalf("Solve() error = %v, want ErrUnsatisfiable", err)
	}
}

func TestAdminAllIncludesUsedDevices(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool:           "gpu",
			SharedCounters: map[string]int64{"slots": 2},
			Devices: []Device{
				{Name: "gpu0", Attributes: map[string]Attribute{"model": StringAttr("A100")}, ConsumesCounters: map[string]int64{"slots": 1}},
				{Name: "gpu1", Attributes: map[string]Attribute{"model": StringAttr("A100")}, ConsumesCounters: map[string]int64{"slots": 1}},
			},
		}},
	}
	existing := []ExistingAllocation{{
		Claim:   "other",
		Node:    "n1",
		Devices: []DeviceRef{{Pool: "gpu", Device: "gpu0"}},
	}}
	claim := &ResourceClaim{
		Name: "admin-all",
		Requests: []Request{{
			Name:           "inspect",
			AdminAccess:    true,
			AllocationMode: All,
			Selectors:      []string{`model == "A100"`},
		}},
	}
	result := mustSolve(t, []Node{node}, claim, existing)
	names := deviceNames(requestResult(t, result, "inspect"))
	if !reflect.DeepEqual(names, []string{"gpu0", "gpu1"}) {
		t.Fatalf("admin All devices = %v, want both devices including the used one", names)
	}
	if len(result.SharedCounters) != 0 {
		t.Fatalf("admin allocation charged counters: %+v", result.SharedCounters)
	}
}

func TestFirstAvailableWithAllAlternative(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool: "gpu",
			Devices: []Device{
				{Name: "h100-0", Attributes: map[string]Attribute{"model": StringAttr("H100")}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "all-fallback",
		Requests: []Request{{
			Name: "gpu",
			FirstAvailable: []SubRequest{
				{Name: "all-a100", AllocationMode: All, Selectors: []string{`model == "A100"`}},
				{Name: "one-h100", Count: 1, Selectors: []string{`model == "H100"`}},
			},
		}},
	}
	result := mustSolve(t, []Node{node}, claim, nil)
	req := requestResult(t, result, "gpu")
	if req.SubRequest != "one-h100" {
		t.Fatalf("subrequest = %q, want one-h100", req.SubRequest)
	}
	if names := deviceNames(req); !reflect.DeepEqual(names, []string{"h100-0"}) {
		t.Fatalf("devices = %v, want [h100-0]", names)
	}
}

func TestMatchAttributeSemverIgnoresBuildAndRejectsMissing(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool: "gpu",
			Devices: []Device{
				{Name: "gpu0", Attributes: map[string]Attribute{"role": StringAttr("a"), "rev": SemverAttr("1.2.3+build1")}},
				{Name: "gpu1", Attributes: map[string]Attribute{"role": StringAttr("b"), "rev": SemverAttr("1.2.3+build2")}},
				{Name: "gpu2", Attributes: map[string]Attribute{"role": StringAttr("b")}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "semver-match",
		Requests: []Request{
			{Name: "a", Count: 1, Selectors: []string{`role == "a"`}},
			{Name: "b", Count: 1, Selectors: []string{`role == "b"`}},
		},
		Constraints: []Constraint{{Requests: []string{"a", "b"}, MatchAttribute: "rev"}},
	}
	result := mustSolve(t, []Node{node}, claim, nil)
	if names := deviceNames(requestResult(t, result, "a")); !reflect.DeepEqual(names, []string{"gpu0"}) {
		t.Fatalf("a devices = %v", names)
	}
	if names := deviceNames(requestResult(t, result, "b")); !reflect.DeepEqual(names, []string{"gpu1"}) {
		t.Fatalf("b devices = %v, want gpu1 (same semver precedence, build ignored)", names)
	}
}

func TestLexicographicDeviceSelection(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{
			{Pool: "pool-b", Devices: []Device{{Name: "gpu-b"}}},
			{Pool: "pool-a", Devices: []Device{{Name: "gpu-a"}}},
		},
	}
	claim := &ResourceClaim{Name: "lex", Requests: []Request{{Name: "two", Count: 2}}}
	result := mustSolve(t, []Node{node}, claim, nil)
	if names := deviceNames(requestResult(t, result, "two")); !reflect.DeepEqual(names, []string{"gpu-a", "gpu-b"}) {
		t.Fatalf("devices = %v, want lexicographic [gpu-a gpu-b]", names)
	}
}

func TestSolveIsDeterministic(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool:           "gpu",
			SharedCounters: map[string]int64{"compute": 8},
			Devices: []Device{
				{Name: "gpu-a", Attributes: map[string]Attribute{"zone": StringAttr("z0")}, ConsumesCounters: map[string]int64{"compute": 2}},
				{Name: "gpu-b", Attributes: map[string]Attribute{"zone": StringAttr("z1")}, ConsumesCounters: map[string]int64{"compute": 2}},
				{Name: "gpu-c", Attributes: map[string]Attribute{"zone": StringAttr("z0")}, ConsumesCounters: map[string]int64{"compute": 3}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "deterministic",
		Requests: []Request{
			{Name: "a", Count: 1},
			{Name: "b", Count: 1},
		},
		Constraints: []Constraint{{MatchAttribute: "zone"}},
	}
	want := mustSolve(t, []Node{node}, claim, nil)
	for i := 0; i < 20; i++ {
		got := mustSolve(t, []Node{node}, claim, nil)
		if !reflect.DeepEqual(got, want) {
			t.Fatalf("iteration %d differs:\n got %+v\nwant %+v", i, got, want)
		}
	}
}

func TestSolveSlicesGroupsByNode(t *testing.T) {
	slices := []ResourceSlice{
		{Name: "a", Pool: "p1", Node: "n1", Devices: []Device{{Name: "gpu-a"}}},
		{Name: "b", Pool: "p2", Node: "n1", Devices: []Device{{Name: "gpu-b"}}},
	}
	claim := &ResourceClaim{Name: "slices", Requests: []Request{{Name: "two", Count: 2}}}
	result, err := SolveSlices(slices, claim, nil)
	if err != nil {
		t.Fatalf("SolveSlices() error: %v", err)
	}
	if result.Node != "n1" {
		t.Fatalf("node = %q, want n1", result.Node)
	}
	if names := deviceNames(requestResult(t, result, "two")); !reflect.DeepEqual(names, []string{"gpu-a", "gpu-b"}) {
		t.Fatalf("devices = %v, want [gpu-a gpu-b]", names)
	}
}

func TestNodeSelectionPrefersLessFragmentation(t *testing.T) {
	nodes := []Node{
		{
			Name: "n1",
			Slices: []ResourceSlice{{
				Pool:           "gpu",
				SharedCounters: map[string]int64{"compute": 7},
				Devices: []Device{
					{Name: "existing", ConsumesCounters: map[string]int64{"compute": 3}},
					{Name: "a-device", ConsumesCounters: map[string]int64{"compute": 1}},
				},
			}},
		},
		{
			Name: "n2",
			Slices: []ResourceSlice{{
				Pool:    "gpu",
				Devices: []Device{{Name: "z-device"}},
			}},
		},
	}
	existing := []ExistingAllocation{{
		Claim:   "other",
		Node:    "n1",
		Devices: []DeviceRef{{Pool: "gpu", Device: "existing"}},
	}}
	claim := &ResourceClaim{Name: "node-select", Requests: []Request{{Name: "one", Count: 1}}}
	result := mustSolve(t, nodes, claim, existing)
	if result.Node != "n2" {
		t.Fatalf("node = %q, want n2 with zero fragmentation", result.Node)
	}
	if names := deviceNames(requestResult(t, result, "one")); !reflect.DeepEqual(names, []string{"z-device"}) {
		t.Fatalf("devices = %v, want [z-device]", names)
	}
}

func TestExistingAllocationNodeFallbackDisambiguates(t *testing.T) {
	nodes := []Node{
		{Name: "n1", Slices: []ResourceSlice{{Pool: "gpu", Devices: []Device{{Name: "gpu0"}}}}},
		{Name: "n2", Slices: []ResourceSlice{{Pool: "gpu", Devices: []Device{{Name: "gpu0"}}}}},
	}
	existing := []ExistingAllocation{{
		Claim:   "other",
		Node:    "n1",
		Devices: []DeviceRef{{Pool: "gpu", Device: "gpu0"}},
	}}
	claim := &ResourceClaim{Name: "disambiguate", Requests: []Request{{Name: "one", Count: 1}}}
	result := mustSolve(t, nodes, claim, existing)
	if result.Node != "n2" {
		t.Fatalf("node = %q, want n2 because n1/gpu0 is already allocated", result.Node)
	}
	if names := deviceNames(requestResult(t, result, "one")); !reflect.DeepEqual(names, []string{"gpu0"}) {
		t.Fatalf("devices = %v, want [gpu0]", names)
	}
}

func TestCapacitySelector(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool: "gpu",
			Devices: []Device{
				{Name: "small", Capacity: map[string]int64{"memory": 40}},
				{Name: "large", Capacity: map[string]int64{"memory": 80}},
			},
		}},
	}
	claim := &ResourceClaim{
		Name: "capacity",
		Requests: []Request{{
			Name: "gpu", Count: 1, Selectors: []string{`capacity.memory >= 80`},
		}},
	}
	result := mustSolve(t, []Node{node}, claim, nil)
	if names := deviceNames(requestResult(t, result, "gpu")); !reflect.DeepEqual(names, []string{"large"}) {
		t.Fatalf("devices = %v, want [large]", names)
	}
}

func TestValidationErrors(t *testing.T) {
	validNode := Node{Name: "n1", Slices: []ResourceSlice{{
		Pool:    "gpu",
		Devices: []Device{{Name: "gpu0"}},
	}}}
	tests := []struct {
		name  string
		nodes []Node
		claim *ResourceClaim
	}{
		{
			name:  "duplicate request",
			nodes: []Node{validNode},
			claim: &ResourceClaim{Requests: []Request{{Name: "a", Count: 1}, {Name: "a", Count: 1}}},
		},
		{
			name:  "exact count zero",
			nodes: []Node{validNode},
			claim: &ResourceClaim{Requests: []Request{{Name: "a", Count: 0}}},
		},
		{
			name:  "all with count",
			nodes: []Node{validNode},
			claim: &ResourceClaim{Requests: []Request{{Name: "a", AllocationMode: All, Count: 1}}},
		},
		{
			name:  "unknown constraint request",
			nodes: []Node{validNode},
			claim: &ResourceClaim{
				Requests:    []Request{{Name: "a", Count: 1}},
				Constraints: []Constraint{{Requests: []string{"missing"}, MatchAttribute: "card"}},
			},
		},
		{
			name:  "both constraint kinds",
			nodes: []Node{validNode},
			claim: &ResourceClaim{
				Requests:    []Request{{Name: "a", Count: 1}},
				Constraints: []Constraint{{MatchAttribute: "card", DistinctAttribute: "card"}},
			},
		},
		{
			name:  "first available with top-level selectors",
			nodes: []Node{validNode},
			claim: &ResourceClaim{Requests: []Request{{
				Name:           "a",
				Selectors:      []string{"true"},
				FirstAvailable: []SubRequest{{Name: "s", Count: 1}},
			}}},
		},
		{
			name: "duplicate device",
			nodes: []Node{{Name: "n1", Slices: []ResourceSlice{{
				Pool: "gpu", Devices: []Device{{Name: "dup"}, {Name: "dup"}},
			}}}},
			claim: &ResourceClaim{Requests: []Request{{Name: "a", Count: 1}}},
		},
		{
			name: "unknown counter",
			nodes: []Node{{Name: "n1", Slices: []ResourceSlice{{
				Pool:    "gpu",
				Devices: []Device{{Name: "gpu0", ConsumesCounters: map[string]int64{"missing": 1}}},
			}}}},
			claim: &ResourceClaim{Requests: []Request{{Name: "a", Count: 1}}},
		},
		{
			name: "negative counter",
			nodes: []Node{{Name: "n1", Slices: []ResourceSlice{{
				Pool:           "gpu",
				SharedCounters: map[string]int64{"compute": -1},
				Devices:        []Device{{Name: "gpu0"}},
			}}}},
			claim: &ResourceClaim{Requests: []Request{{Name: "a", Count: 1}}},
		},
		{
			name: "invalid semver",
			nodes: []Node{{Name: "n1", Slices: []ResourceSlice{{
				Pool:    "gpu",
				Devices: []Device{{Name: "gpu0", Attributes: map[string]Attribute{"driver": SemverAttr("nope")}}},
			}}}},
			claim: &ResourceClaim{Requests: []Request{{Name: "a", Count: 1}}},
		},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			if _, err := Solve(tt.nodes, tt.claim, nil); !errors.Is(err, ErrInvalidInput) {
				t.Fatalf("Solve() error = %v, want ErrInvalidInput", err)
			}
		})
	}
}

func TestUnsatisfiable(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool:    "gpu",
			Devices: []Device{{Name: "h100", Attributes: map[string]Attribute{"model": StringAttr("H100")}}},
		}},
	}
	claim := &ResourceClaim{
		Name: "no-gpu",
		Requests: []Request{{
			Name: "gpu", Count: 1, Selectors: []string{`model == "A100"`},
		}},
	}
	if _, err := Solve([]Node{node}, claim, nil); !errors.Is(err, ErrUnsatisfiable) {
		t.Fatalf("Solve() error = %v, want ErrUnsatisfiable", err)
	}
}

func TestInvalidSelectorWrapsBothErrors(t *testing.T) {
	node := Node{Name: "n1", Slices: []ResourceSlice{{Pool: "gpu", Devices: []Device{{Name: "gpu0"}}}}}
	claim := &ResourceClaim{Requests: []Request{{
		Name: "gpu", Count: 1, Selectors: []string{`model ==`},
	}}}
	_, err := Solve([]Node{node}, claim, nil)
	if !errors.Is(err, ErrInvalidInput) || !errors.Is(err, ErrExpression) {
		t.Fatalf("error = %v, want both ErrInvalidInput and ErrExpression", err)
	}
}

func TestInvalidSemverWrapsBothErrors(t *testing.T) {
	node := Node{Name: "n1", Slices: []ResourceSlice{{
		Pool:    "gpu",
		Devices: []Device{{Name: "gpu0", Attributes: map[string]Attribute{"driver": SemverAttr("bad")}}},
	}}}
	claim := &ResourceClaim{Requests: []Request{{Name: "gpu", Count: 1}}}
	_, err := Solve([]Node{node}, claim, nil)
	if !errors.Is(err, ErrInvalidInput) || !errors.Is(err, ErrInvalidSemver) {
		t.Fatalf("error = %v, want both ErrInvalidInput and ErrInvalidSemver", err)
	}
}
