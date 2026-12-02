package topologymanager_test

import (
	"errors"
	"fmt"
	"reflect"
	"sync"
	"testing"

	topo "prescreen.local/ps-261c1018dc/topologymanager"
)

const (
	testMi int64 = 1 << 20
	testGi int64 = 1 << 30
)

func testMask(t *testing.T, nodes ...int) topo.Mask {
	t.Helper()
	mask, err := topo.MaskFromNodes(nodes...)
	if err != nil {
		t.Fatalf("MaskFromNodes(%v): %v", nodes, err)
	}
	return mask
}

func mustNoErr(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
}

func mustErr(t *testing.T, err error) {
	t.Helper()
	if err == nil {
		t.Fatal("expected an error, got nil")
	}
}

func assertEqual[T comparable](t *testing.T, got, want T) {
	t.Helper()
	if got != want {
		t.Fatalf("got %#v, want %#v", got, want)
	}
}

func assertDeepEqual(t *testing.T, got, want any) {
	t.Helper()
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("deep equality mismatch\ngot:  %#v\nwant: %#v", got, want)
	}
}

func cpuIDRange(start, end int) []int {
	cpus := make([]int, 0, end-start)
	for cpu := start; cpu < end; cpu++ {
		cpus = append(cpus, cpu)
	}
	return cpus
}

func testDevice(id string, class topo.ResourceClass, node int) topo.PCIDevice {
	return topo.PCIDevice{ID: id, Class: class, NUMANode: node}
}

// fourNUMATopology is a heterogeneous 4-NUMA machine:
// node 0 has 4 CPUs, 64 GiB RAM and GPU0/NIC0;
// node 1 has 8 CPUs, 32 GiB RAM and GPU1/NIC1;
// node 2 has 8 CPUs, 128 GiB RAM, 1 TiB? no, 16 x 1 GiB huge pages and GPU2/NIC2;
// node 3 has 4 CPUs, 64 GiB RAM and only NIC3 (no GPU).
func fourNUMATopology() topo.Topology {
	return topo.Topology{Nodes: []topo.NUMANodeTopology{
		{
			ID:          0,
			CPUIDs:      cpuIDRange(0, 4),
			MemoryBytes: 64 * testGi,
			HugePages:   []topo.HugePageTopology{{SizeBytes: 2 * testMi, Count: 4096}},
			Devices: []topo.PCIDevice{
				testDevice("gpu0", topo.ResourceGPU, 0),
				testDevice("nic0", topo.ResourceNIC, 0),
			},
		},
		{
			ID:          1,
			CPUIDs:      cpuIDRange(4, 12),
			MemoryBytes: 32 * testGi,
			HugePages:   []topo.HugePageTopology{{SizeBytes: 2 * testMi, Count: 8192}},
			Devices: []topo.PCIDevice{
				testDevice("gpu1", topo.ResourceGPU, 1),
				testDevice("nic1", topo.ResourceNIC, 1),
			},
		},
		{
			ID:          2,
			CPUIDs:      cpuIDRange(12, 20),
			MemoryBytes: 128 * testGi,
			HugePages:   []topo.HugePageTopology{{SizeBytes: testGi, Count: 16}},
			Devices: []topo.PCIDevice{
				testDevice("gpu2", topo.ResourceGPU, 2),
				testDevice("nic2", topo.ResourceNIC, 2),
			},
		},
		{
			ID:          3,
			CPUIDs:      cpuIDRange(20, 24),
			MemoryBytes: 64 * testGi,
			Devices: []topo.PCIDevice{
				testDevice("nic3", topo.ResourceNIC, 3),
			},
		},
	}}
}

func newTestManager(t *testing.T, policy topo.Policy, scope topo.Scope) *topo.TopologyManager {
	t.Helper()
	manager, err := topo.NewTopologyManager(policy, scope, fourNUMATopology())
	mustNoErr(t, err)
	return manager
}

func TestMaskOperations(t *testing.T) {
	mask := testMask(t, 0, 2)
	assertEqual(t, mask.Uint64(), uint64(0b0101))
	assertDeepEqual(t, mask.Nodes(), []int{0, 2})
	assertEqual(t, mask.Count(), 2)
	assertEqual(t, mask.IsSingleNode(), false)
	assertEqual(t, testMask(t, 3).IsSingleNode(), true)
	assertEqual(t, mask.Intersect(testMask(t, 1, 2)).Uint64(), uint64(0b0100))
	assertEqual(t, mask.Union(testMask(t, 1)).Uint64(), uint64(0b0111))
	assertEqual(t, mask.Contains(testMask(t, 2)), true)

	parsed, err := topo.ParseMask("0b1010")
	mustNoErr(t, err)
	assertEqual(t, parsed.Uint64(), uint64(0b1010))

	_, err = topo.ParseMask("0b2")
	mustErr(t, err)
	_, err = topo.MaskFromNodes(64)
	mustErr(t, err)
}

func TestPolicyAndScopeParsing(t *testing.T) {
	values := map[string]topo.Policy{
		"none":             topo.PolicyNone,
		"BEST-EFFORT":      topo.PolicyBestEffort,
		"Restricted":       topo.PolicyRestricted,
		"single-numa-node": topo.PolicySingleNUMANode,
	}
	for raw, want := range values {
		got, err := topo.ParsePolicy(raw)
		mustNoErr(t, err)
		assertEqual(t, got, want)
	}
	assertEqual(t, topo.PolicySingleNumaNode, topo.PolicySingleNUMANode)

	for _, raw := range []string{"", "unknown", "single"} {
		_, err := topo.ParsePolicy(raw)
		mustErr(t, err)
	}

	scope, err := topo.ParseScope("POD")
	mustNoErr(t, err)
	assertEqual(t, scope, topo.ScopePod)
	_, err = topo.ParseScope("node")
	mustErr(t, err)
}

func TestCoordinatorEnumeratesCartesianProductAndSelectsPreferredMinimum(t *testing.T) {
	providers := []topo.ProviderHints{
		{
			ProviderID:    "cpu",
			ResourceClass: topo.ResourceCPU,
			Hints: []topo.Hint{
				{NUMANodeAffinity: testMask(t, 0, 1), Preferred: true},
				{NUMANodeAffinity: testMask(t, 0), Preferred: false},
			},
		},
		{
			ProviderID:    "memory",
			ResourceClass: topo.ResourceMemory,
			Hints: []topo.Hint{
				{NUMANodeAffinity: testMask(t, 0, 2), Preferred: true},
				{NUMANodeAffinity: testMask(t, 0), Preferred: true},
			},
		},
	}

	coordinator := topo.MustNewCoordinator(topo.PolicyRestricted)
	decision, err := coordinator.Evaluate(topo.ScopeContainer, "container-1", providers)
	mustNoErr(t, err)

	assertEqual(t, decision.CombinationCount, 4)
	assertEqual(t, len(decision.Candidates), 4)
	assertEqual(t, decision.Admitted, true)
	assertEqual(t, decision.Preferred, true)
	assertEqual(t, decision.Affinity.Uint64(), uint64(1))
	assertEqual(t, decision.Selected.NodeCount, 1)
	assertDeepEqual(t, decision.Selected.Combination, []int{0, 0})
	assertEqual(t, decision.Selected.Selections["cpu"].NUMANodeAffinity.Uint64(), uint64(0b0011))
	assertEqual(t, decision.Selected.Selections["memory"].NUMANodeAffinity.Uint64(), uint64(0b0101))
	assertEqual(t, decision.Candidates[0].Ordinal, 0)

	bestPreferred, err := topo.OptimalAffinity(providers)
	mustNoErr(t, err)
	assertEqual(t, bestPreferred.Affinity.Uint64(), uint64(1))
	assertEqual(t, bestPreferred.Preferred, true)
}

func TestContainerAndPodScopeProduceDifferentAlignmentDomains(t *testing.T) {
	trainerHints := []topo.ProviderHints{
		{
			ProviderID:    "cpu",
			ResourceClass: topo.ResourceCPU,
			Hints: []topo.Hint{
				{NUMANodeAffinity: testMask(t, 0), Preferred: true},
				{NUMANodeAffinity: testMask(t, 1), Preferred: true},
				{NUMANodeAffinity: testMask(t, 2), Preferred: true},
			},
		},
		{
			ProviderID:    "gpu",
			ResourceClass: topo.ResourceGPU,
			Hints: []topo.Hint{
				{NUMANodeAffinity: testMask(t, 0), Preferred: true},
				{NUMANodeAffinity: testMask(t, 1), Preferred: true},
				{NUMANodeAffinity: testMask(t, 2), Preferred: true},
			},
		},
	}
	storageHints := []topo.ProviderHints{
		{
			ProviderID:    "memory",
			ResourceClass: topo.ResourceMemory,
			Hints:         []topo.Hint{{NUMANodeAffinity: testMask(t, 1), Preferred: true}},
		},
		{
			ProviderID:    "nic",
			ResourceClass: topo.ResourceNIC,
			Hints: []topo.Hint{
				{NUMANodeAffinity: testMask(t, 1), Preferred: true},
				{NUMANodeAffinity: testMask(t, 2), Preferred: true},
			},
		},
	}

	coordinator := topo.MustNewCoordinator(topo.PolicyRestricted)
	trainerDecision, err := coordinator.Evaluate(topo.ScopeContainer, "trainer", trainerHints)
	mustNoErr(t, err)
	assertEqual(t, trainerDecision.Affinity.Uint64(), uint64(1))

	storageDecision, err := coordinator.Evaluate(topo.ScopeContainer, "storage", storageHints)
	mustNoErr(t, err)
	assertEqual(t, storageDecision.Affinity.Uint64(), uint64(2))

	manager := newTestManager(t, topo.PolicyRestricted, topo.ScopePod)
	podDecision, err := manager.EvaluatePod(topo.PodRequest{
		ID: "ai-pod",
		Containers: []topo.ContainerRequest{
			{ID: "trainer", ProviderHints: trainerHints},
			{ID: "storage", ProviderHints: storageHints},
		},
	})
	mustNoErr(t, err)
	assertEqual(t, podDecision.Scope, topo.ScopePod)
	assertEqual(t, podDecision.TargetID, "ai-pod")
	assertEqual(t, podDecision.Admitted, true)
	assertEqual(t, podDecision.Affinity.Uint64(), uint64(2))
	assertEqual(t, podDecision.Preferred, true)
	assertDeepEqual(t, podDecision.Selected.Combination, []int{1, 1, 0, 0})

	cached, ok := manager.Decision(topo.ScopePod, "ai-pod")
	if !ok {
		t.Fatal("pod decision was not cached")
	}
	assertEqual(t, cached.Affinity.Uint64(), uint64(2))

	trainerViaManager, err := manager.EvaluateContainer(topo.ContainerRequest{
		ID:            "trainer",
		ProviderHints: trainerHints,
	})
	mustNoErr(t, err)
	assertEqual(t, trainerViaManager.Scope, topo.ScopeContainer)
	assertEqual(t, trainerViaManager.Affinity.Uint64(), uint64(1))
}

func TestPolicyAdmissionRules(t *testing.T) {
	preferredSingle := []topo.ProviderHints{{
		ProviderID: "cpu", Hints: []topo.Hint{{NUMANodeAffinity: testMask(t, 0), Preferred: true}},
	}, {
		ProviderID: "memory", Hints: []topo.Hint{{NUMANodeAffinity: testMask(t, 0), Preferred: true}},
	}}
	nonPreferredSingle := []topo.ProviderHints{{
		ProviderID: "cpu", Hints: []topo.Hint{{NUMANodeAffinity: testMask(t, 0), Preferred: false}},
	}, {
		ProviderID: "memory", Hints: []topo.Hint{{NUMANodeAffinity: testMask(t, 0), Preferred: true}},
	}}
	preferredMultiNode := []topo.ProviderHints{{
		ProviderID: "cpu", Hints: []topo.Hint{{NUMANodeAffinity: testMask(t, 0, 1), Preferred: true}},
	}, {
		ProviderID: "memory", Hints: []topo.Hint{{NUMANodeAffinity: testMask(t, 0, 1), Preferred: true}},
	}}
	incompatible := []topo.ProviderHints{{
		ProviderID: "cpu", Hints: []topo.Hint{{NUMANodeAffinity: testMask(t, 0), Preferred: true}},
	}, {
		ProviderID: "memory", Hints: []topo.Hint{{NUMANodeAffinity: testMask(t, 1), Preferred: true}},
	}}

	tests := []struct {
		name          string
		policy        topo.Policy
		providers     []topo.ProviderHints
		wantAdmitted  bool
		wantMask      uint64
		wantPreferred bool
	}{
		{name: "none preferred", policy: topo.PolicyNone, providers: preferredSingle, wantAdmitted: true, wantMask: 1, wantPreferred: true},
		{name: "best-effort preferred", policy: topo.PolicyBestEffort, providers: preferredSingle, wantAdmitted: true, wantMask: 1, wantPreferred: true},
		{name: "restricted preferred", policy: topo.PolicyRestricted, providers: preferredSingle, wantAdmitted: true, wantMask: 1, wantPreferred: true},
		{name: "single preferred", policy: topo.PolicySingleNUMANode, providers: preferredSingle, wantAdmitted: true, wantMask: 1, wantPreferred: true},

		{name: "none accepts non-preferred", policy: topo.PolicyNone, providers: nonPreferredSingle, wantAdmitted: true, wantMask: 1, wantPreferred: false},
		{name: "best-effort accepts non-preferred", policy: topo.PolicyBestEffort, providers: nonPreferredSingle, wantAdmitted: true, wantMask: 1, wantPreferred: false},
		{name: "restricted rejects non-preferred", policy: topo.PolicyRestricted, providers: nonPreferredSingle, wantAdmitted: false},
		{name: "single accepts non-preferred single node", policy: topo.PolicySingleNUMANode, providers: nonPreferredSingle, wantAdmitted: true, wantMask: 1, wantPreferred: false},

		{name: "none accepts multi-node", policy: topo.PolicyNone, providers: preferredMultiNode, wantAdmitted: true, wantMask: 3, wantPreferred: true},
		{name: "best-effort accepts multi-node", policy: topo.PolicyBestEffort, providers: preferredMultiNode, wantAdmitted: true, wantMask: 3, wantPreferred: true},
		{name: "restricted accepts preferred multi-node", policy: topo.PolicyRestricted, providers: preferredMultiNode, wantAdmitted: true, wantMask: 3, wantPreferred: true},
		{name: "single rejects multi-node", policy: topo.PolicySingleNUMANode, providers: preferredMultiNode, wantAdmitted: false},

		{name: "none accepts incompatible zero mask", policy: topo.PolicyNone, providers: incompatible, wantAdmitted: true, wantMask: 0, wantPreferred: false},
		{name: "best-effort accepts incompatible zero mask", policy: topo.PolicyBestEffort, providers: incompatible, wantAdmitted: true, wantMask: 0, wantPreferred: false},
		{name: "restricted rejects incompatible", policy: topo.PolicyRestricted, providers: incompatible, wantAdmitted: false},
		{name: "single rejects incompatible", policy: topo.PolicySingleNUMANode, providers: incompatible, wantAdmitted: false},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			coordinator := topo.MustNewCoordinator(test.policy)
			decision, err := coordinator.Evaluate(topo.ScopeContainer, "policy-case", test.providers)
			mustNoErr(t, err)
			assertEqual(t, decision.Admitted, test.wantAdmitted)
			if test.wantAdmitted {
				assertEqual(t, decision.Affinity.Uint64(), test.wantMask)
				assertEqual(t, decision.Preferred, test.wantPreferred)
			}
			if !test.wantAdmitted {
				if decision.Rejection == nil {
					t.Fatal("expected rejection details")
				}
			}
		})
	}

	manager := newTestManager(t, topo.PolicyRestricted, topo.ScopeContainer)
	_, decision, err := manager.AllocateContainer(topo.ContainerRequest{
		ID:            "rejected-container",
		ProviderHints: nonPreferredSingle,
	})
	if err == nil {
		t.Fatal("expected AdmissionError for restricted rejection")
	}
	var admissionError *topo.AdmissionError
	if !errors.As(err, &admissionError) {
		t.Fatalf("expected *topo.AdmissionError, got %T: %v", err, err)
	}
	if !errors.Is(err, topo.ErrTopologyRejected) {
		t.Fatalf("expected errors.Is(%v, ErrTopologyRejected)", err)
	}
	if decision == nil || decision.Admitted {
		t.Fatal("expected rejected decision in AdmissionError")
	}
}

func TestBestEffortZeroIntersectionFallsBackToWholeTopology(t *testing.T) {
	manager := newTestManager(t, topo.PolicyBestEffort, topo.ScopeContainer)
	incompatible := []topo.ProviderHints{
		{ProviderID: "cpu", ResourceClass: topo.ResourceCPU, Hints: []topo.Hint{{NUMANodeAffinity: testMask(t, 0), Preferred: true}}},
		{ProviderID: "memory", ResourceClass: topo.ResourceMemory, Hints: []topo.Hint{{NUMANodeAffinity: testMask(t, 1), Preferred: true}}},
	}
	request := topo.ResourceRequest{CPUCores: 2, MemoryBytes: 8 * testGi}
	lease, decision, err := manager.AllocateContainer(topo.ContainerRequest{
		ID:            "best-effort-fallback",
		ProviderHints: incompatible,
		Resources:     &request,
	})
	mustNoErr(t, err)
	if decision == nil || !decision.Admitted {
		t.Fatal("best-effort should admit zero-intersection combinations")
	}
	assertEqual(t, decision.Affinity.IsZero(), true)
	assertEqual(t, lease.Affinity().Count(), 4)
	assertDeepEqual(t, lease.CPUs(), []int{0, 1})
	assertDeepEqual(t, lease.Assignment().MemoryByNode, map[int]int64{0: 8 * testGi})
	mustNoErr(t, lease.Release())
}

func TestFourNUMANodeHeterogeneousEndToEndOptimalNode2(t *testing.T) {
	manager := newTestManager(t, topo.PolicyRestricted, topo.ScopeContainer)
	request := topo.ResourceRequest{
		CPUCores:    4,
		MemoryBytes: 48 * testGi,
		HugePages:   map[int64]int{testGi: 8},
		PCIDevices: []topo.DeviceRequest{
			{Class: topo.ResourceGPU, Count: 1},
			{Class: topo.ResourceNIC, Count: 1},
		},
	}
	container := topo.ContainerRequest{
		ID:            "ai-primary",
		PodID:         "ai-pod",
		Role:          topo.ContainerRoleRegular,
		Resources:     &request,
		ProviderHints: manager.Inventory().ProviderHintsForRequest(request),
	}
	lease, decision, err := manager.AllocateContainer(container)
	mustNoErr(t, err)
	if !decision.Admitted {
		t.Fatalf("expected admission: %s", decision.Reason)
	}
	assertEqual(t, decision.Affinity.Uint64(), uint64(1<<2))
	assertEqual(t, decision.Preferred, true)

	assignment := lease.Assignment()
	assertDeepEqual(t, assignment.CPUIDs, []int{12, 13, 14, 15})
	assertDeepEqual(t, assignment.MemoryByNode, map[int]int64{2: 48 * testGi})
	assertDeepEqual(t, assignment.HugePages, []topo.HugePageAllocation{{Node: 2, SizeBytes: testGi, Count: 8}})
	assertDeepEqual(t, assignment.DeviceIDs, []string{"gpu2", "nic2"})

	snapshot := manager.Inventory().Snapshot()
	assertEqual(t, snapshot.CPUOwner[12], "ai-primary")
	assertEqual(t, snapshot.DeviceOwner["gpu2"], "ai-primary")
	assertEqual(t, snapshot.DeviceOwner["nic2"], "ai-primary")
}

func TestFragmentationShiftsOptimalAffinityAndReleaseReturnsMask(t *testing.T) {
	manager := newTestManager(t, topo.PolicyRestricted, topo.ScopeContainer)
	request := topo.ResourceRequest{
		CPUCores:    4,
		MemoryBytes: 32 * testGi,
		HugePages:   map[int64]int{2 * testMi: 1024},
		PCIDevices: []topo.DeviceRequest{
			{Class: topo.ResourceGPU, Count: 1},
			{Class: topo.ResourceNIC, Count: 1},
		},
	}

	first := allocateGenerated(t, manager, "fragment-node0", request)
	firstDecision := first.decision
	assertEqual(t, firstDecision.Affinity.Uint64(), uint64(1<<0))
	assertDeepEqual(t, first.lease.CPUs(), []int{0, 1, 2, 3})
	assertDeepEqual(t, first.lease.Devices(), []string{"gpu0", "nic0"})

	second := allocateGenerated(t, manager, "fragment-node1", request)
	assertEqual(t, second.decision.Affinity.Uint64(), uint64(1<<1))
	assertEqual(t, second.decision.Preferred, true)
	assertDeepEqual(t, second.lease.CPUs(), []int{4, 5, 6, 7})
	assertDeepEqual(t, second.lease.Devices(), []string{"gpu1", "nic1"})

	_, err := manager.ReleaseContainer("fragment-node0")
	mustNoErr(t, err)
	_, err = manager.ReleaseContainer("fragment-node1")
	mustNoErr(t, err)

	snapshot := manager.Inventory().Snapshot()
	assertEqual(t, len(snapshot.CPUOwner), 0)
	assertEqual(t, len(snapshot.MemoryAllocated), 0)
	assertEqual(t, len(snapshot.HugeAllocated), 0)
	assertEqual(t, len(snapshot.DeviceOwner), 0)
	assertEqual(t, len(snapshot.LeaseIDs), 0)

	_, err = manager.ReleaseContainer("fragment-node0")
	mustErr(t, err)
}

type generatedAllocation struct {
	lease    *topo.Lease
	decision *topo.Decision
}

func allocateGenerated(t *testing.T, manager *topo.TopologyManager, id string, request topo.ResourceRequest) generatedAllocation {
	t.Helper()
	requestCopy := request
	container := topo.ContainerRequest{
		ID:            id,
		PodID:         "fragment-pod",
		Role:          topo.ContainerRoleRegular,
		Resources:     &requestCopy,
		ProviderHints: manager.Inventory().ProviderHintsForRequest(requestCopy),
	}
	lease, decision, err := manager.AllocateContainer(container)
	if err != nil {
		t.Fatalf("AllocateContainer(%s): %v", id, err)
	}
	if !decision.Admitted {
		t.Fatalf("container %s rejected: %s", id, decision.Reason)
	}
	return generatedAllocation{lease: lease, decision: decision}
}

func TestInitContainerReuseAfterAtomicReturn(t *testing.T) {
	manager := newTestManager(t, topo.PolicyRestricted, topo.ScopeContainer)
	initRequest := topo.ResourceRequest{
		CPUCores:    2,
		MemoryBytes: 8 * testGi,
		PCIDevices:  []topo.DeviceRequest{{Class: topo.ResourceGPU, Count: 1}},
	}
	initContainer := topo.ContainerRequest{
		ID:            "init-gpu",
		PodID:         "reuse-pod",
		Role:          topo.ContainerRoleInit,
		Resources:     &initRequest,
		ProviderHints: manager.Inventory().ProviderHintsForRequest(initRequest),
	}
	initLease, initDecision, err := manager.AllocateContainer(initContainer)
	mustNoErr(t, err)
	assertEqual(t, initDecision.Affinity.Uint64(), uint64(1))
	assertDeepEqual(t, initLease.CPUs(), []int{0, 1})
	assertDeepEqual(t, initLease.Devices(), []string{"gpu0"})

	appRequest := topo.ResourceRequest{
		CPUCores:    2,
		MemoryBytes: 8 * testGi,
		PCIDevices:  []topo.DeviceRequest{{Class: topo.ResourceGPU, Count: 1}},
	}
	appContainer := topo.ContainerRequest{
		ID:        "app-gpu",
		PodID:     "reuse-pod",
		Role:      topo.ContainerRoleRegular,
		Resources: &appRequest,
	}
	returnedInit, appLease, appDecision, err := manager.ReleaseInitAndAllocateApp("init-gpu", appContainer)
	mustNoErr(t, err)
	assertEqual(t, returnedInit.ContainerID(), "init-gpu")
	assertEqual(t, returnedInit.Released(), true)
	assertEqual(t, appLease.ContainerID(), "app-gpu")
	assertEqual(t, appDecision.Affinity.Uint64(), uint64(1))
	assertDeepEqual(t, appLease.CPUs(), []int{0, 1})
	assertDeepEqual(t, appLease.Devices(), []string{"gpu0"})

	snapshot := manager.Inventory().Snapshot()
	assertEqual(t, snapshot.CPUOwner[0], "app-gpu")
	assertEqual(t, snapshot.CPUOwner[1], "app-gpu")
	assertEqual(t, snapshot.DeviceOwner["gpu0"], "app-gpu")
	assertDeepEqual(t, snapshot.LeaseIDs, []string{"app-gpu"})

	mustNoErr(t, appLease.Release())
	snapshot = manager.Inventory().Snapshot()
	assertEqual(t, len(snapshot.CPUOwner), 0)
	assertEqual(t, len(snapshot.DeviceOwner), 0)
	assertEqual(t, len(snapshot.LeaseIDs), 0)
}

func TestInitLeaseTransferWithoutReturningToPool(t *testing.T) {
	inventory, err := topo.NewInventory(fourNUMATopology())
	mustNoErr(t, err)
	lease, err := inventory.Reserve("init", "reuse-pod", testMask(t, 0), topo.ResourceRequest{CPUCores: 2})
	mustNoErr(t, err)
	assertDeepEqual(t, lease.CPUs(), []int{0, 1})

	transferred, err := inventory.TransferLease("init", "app")
	mustNoErr(t, err)
	assertEqual(t, transferred.ContainerID(), "app")

	if _, ok := inventory.Lease("init"); ok {
		t.Fatal("source init lease still exists after transfer")
	}
	assignment, ok := inventory.Lease("app")
	if !ok {
		t.Fatal("destination app lease missing after transfer")
	}
	assertDeepEqual(t, assignment.CPUIDs, []int{0, 1})

	snapshot := inventory.Snapshot()
	assertEqual(t, snapshot.CPUOwner[0], "app")
	assertEqual(t, snapshot.CPUOwner[1], "app")
	mustNoErr(t, transferred.Release())
	assertEqual(t, len(inventory.Snapshot().CPUOwner), 0)
}

func TestConcurrentReserveAndAtomicRelease(t *testing.T) {
	inventory, err := topo.NewInventory(fourNUMATopology())
	mustNoErr(t, err)

	const containerCount = 6
	const coresPerContainer = 4
	allNodesMask := topo.MaskFromUint64(0b1111)
	var wg sync.WaitGroup
	leases := make([]*topo.Lease, containerCount)
	errCh := make(chan error, containerCount)

	for i := 0; i < containerCount; i++ {
		wg.Add(1)
		go func(index int) {
			defer wg.Done()
			id := fmt.Sprintf("concurrent-%02d", index)
			lease, reserveErr := inventory.Reserve(
				id,
				"concurrent-pod",
				allNodesMask,
				topo.ResourceRequest{CPUCores: coresPerContainer},
			)
			if reserveErr != nil {
				errCh <- reserveErr
				return
			}
			leases[index] = lease
		}(i)
	}
	wg.Wait()
	close(errCh)
	for reserveErr := range errCh {
		t.Fatalf("concurrent reserve failed: %v", reserveErr)
	}

	snapshot := inventory.Snapshot()
	assertEqual(t, len(snapshot.CPUOwner), containerCount*coresPerContainer)
	allCPUs := make(map[int]struct{}, containerCount*coresPerContainer)
	for _, lease := range leases {
		if lease == nil {
			t.Fatal("missing lease")
		}
		for _, cpuID := range lease.CPUs() {
			if _, duplicate := allCPUs[cpuID]; duplicate {
				t.Fatalf("CPU %d allocated to multiple leases", cpuID)
			}
			allCPUs[cpuID] = struct{}{}
		}
	}
	assertEqual(t, len(allCPUs), containerCount*coresPerContainer)

	var releaseWG sync.WaitGroup
	releaseErrCh := make(chan error, containerCount)
	for _, lease := range leases {
		releaseWG.Add(1)
		go func(activeLease *topo.Lease) {
			defer releaseWG.Done()
			if releaseErr := activeLease.Release(); releaseErr != nil {
				releaseErrCh <- releaseErr
			}
		}(lease)
	}
	releaseWG.Wait()
	close(releaseErrCh)
	for releaseErr := range releaseErrCh {
		t.Fatalf("concurrent release failed: %v", releaseErr)
	}

	finalSnapshot := inventory.Snapshot()
	assertEqual(t, len(finalSnapshot.CPUOwner), 0)
	assertEqual(t, len(finalSnapshot.LeaseIDs), 0)
}

func TestInvalidEvaluationInputs(t *testing.T) {
	coordinator := topo.MustNewCoordinator(topo.PolicyBestEffort)
	_, err := coordinator.Evaluate(topo.ScopeContainer, "bad", nil)
	mustErr(t, err)

	_, err = coordinator.Evaluate(topo.Scope("node"), "bad", []topo.ProviderHints{{
		ProviderID: "cpu",
		Hints:      []topo.Hint{{NUMANodeAffinity: testMask(t, 0), Preferred: true}},
	}})
	mustErr(t, err)

	_, err = coordinator.Evaluate(topo.ScopeContainer, "bad", []topo.ProviderHints{
		{ProviderID: "cpu", Hints: nil},
	})
	mustErr(t, err)

	_, err = coordinator.Evaluate(topo.ScopeContainer, "bad", []topo.ProviderHints{
		{ProviderID: "cpu", Hints: []topo.Hint{{NUMANodeAffinity: testMask(t, 0)}}},
		{ProviderID: "cpu", Hints: []topo.Hint{{NUMANodeAffinity: testMask(t, 1)}}},
	})
	mustErr(t, err)

	_, err = topo.NewInventory(topo.Topology{})
	mustErr(t, err)
}
