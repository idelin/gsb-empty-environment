package gang

import (
	"errors"
	"fmt"
	"testing"
)

func makeTopology(racks, nodesPerRack, numasPerNode, islandsPerNUMA, gpusPerIsland int) *Topology {
	topology := &Topology{}
	for r := 0; r < racks; r++ {
		rack := Rack{ID: fmt.Sprintf("r%d", r)}
		for n := 0; n < nodesPerRack; n++ {
			node := Node{ID: fmt.Sprintf("r%d-n%d", r, n)}
			for u := 0; u < numasPerNode; u++ {
				numa := NUMA{ID: fmt.Sprintf("r%d-n%d-u%d", r, n, u)}
				for i := 0; i < islandsPerNUMA; i++ {
					island := Island{ID: fmt.Sprintf("r%d-n%d-u%d-i%d", r, n, u, i)}
					for g := 0; g < gpusPerIsland; g++ {
						island.GPUs = append(island.GPUs, GPU{
							ID:          fmt.Sprintf("r%d-n%d-u%d-i%d-g%d", r, n, u, i, g),
							MemoryMiB:   81920,
							NICAffinity: []string{fmt.Sprintf("r%d-n%d-rdma", r, n)},
						})
					}
					numa.Islands = append(numa.Islands, island)
				}
				node.NUMAs = append(node.NUMAs, numa)
			}
			rack.Nodes = append(rack.Nodes, node)
		}
		topology.Racks = append(topology.Racks, rack)
	}
	if err := topology.Normalize(); err != nil {
		panic(err)
	}
	return topology
}

func makeJob(id string, total, perWorker, minWorkers, priority int, topo TopologyRequirement) Job {
	return Job{
		ID:                  id,
		TotalGPUs:           total,
		GPUsPerWorker:       perWorker,
		MinWorkers:          minWorkers,
		TopologyRequirement: topo,
		Priority:            priority,
	}
}

func TestGangAllocationIsAtomic(t *testing.T) {
	topology := makeTopology(1, 1, 2, 2, 4) // 16 GPUs
	job := makeJob("too-large", 24, 8, 2, 10, AnyTopology)

	allocation, err := PlanGang(topology, job, nil)
	if err == nil || allocation != nil {
		t.Fatalf("expected no allocation for an oversized gang, got %#v, %v", allocation, err)
	}
	if !errors.Is(err, ErrInsufficientResources) {
		t.Fatalf("expected insufficient resources, got %v", err)
	}

	scheduler, err := NewScheduler(topology)
	if err != nil {
		t.Fatal(err)
	}
	if err := scheduler.Submit(job); err != nil {
		t.Fatal(err)
	}
	report := scheduler.Schedule()
	if len(report.Decisions) != 1 || report.Decisions[0].Action != DecisionWaiting {
		t.Fatalf("expected one waiting decision, got %#v", report.Decisions)
	}
	if len(scheduler.Occupancy()) != 0 {
		t.Fatalf("a failed gang must not leave partial occupancy: %#v", scheduler.Occupancy())
	}
	if report.Running != 0 || report.Pending != 1 {
		t.Fatalf("unexpected counts: %#v", report)
	}
}

func TestStrictNVLinkAndSameNUMAHardConstraints(t *testing.T) {
	topology := makeTopology(1, 1, 1, 2, 4) // 8 GPUs, two 4-GPU islands

	strict8 := makeJob("strict-8", 8, 8, 1, 10, StrictNVLink)
	if allocation, err := PlanGang(topology, strict8, nil); err == nil || allocation != nil {
		t.Fatalf("8-GPU worker cannot fit a 4-GPU NVLink island: %#v, %v", allocation, err)
	} else if !errors.Is(err, ErrTopologyUnsatisfiable) {
		t.Fatalf("expected topology error, got %v", err)
	}

	strict4 := makeJob("strict-4", 8, 4, 2, 10, StrictNVLink)
	allocation, err := PlanGang(topology, strict4, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(allocation.Workers) != 2 {
		t.Fatalf("expected two workers, got %#v", allocation.Workers)
	}
	for _, worker := range allocation.Workers {
		if len(worker.IslandIDs) != 1 {
			t.Fatalf("STRICT_NVLINK worker spans islands: %#v", worker)
		}
	}
	strictOne := makeJob("strict-one", 4, 4, 1, 10, StrictNVLink)
	allocation, err = PlanGang(topology, strictOne, nil)
	if err != nil {
		t.Fatalf("single strict worker should fit one island: %v", err)
	}
	if len(allocation.Workers) != 1 || len(allocation.Workers[0].IslandIDs) != 1 {
		t.Fatalf("unexpected single-worker placement: %#v", allocation)
	}

	numaTopology := makeTopology(1, 1, 2, 1, 4) // two 4-GPU NUMAs
	sameNUMA8 := makeJob("numa-8", 8, 8, 1, 10, SameNUMA)
	if allocation, err := PlanGang(numaTopology, sameNUMA8, nil); err == nil || allocation != nil {
		t.Fatalf("8-GPU worker cannot fit a 4-GPU NUMA: %#v, %v", allocation, err)
	}

	sameNUMA4 := makeJob("numa-4", 8, 4, 2, 10, SameNUMA)
	allocation, err = PlanGang(numaTopology, sameNUMA4, nil)
	if err != nil {
		t.Fatal(err)
	}
	for _, worker := range allocation.Workers {
		if len(worker.NUMAIDs) != 1 {
			t.Fatalf("SAME_NUMA worker spans NUMAs: %#v", worker)
		}
	}
}

func TestWholeNodePackingAndRackPreference(t *testing.T) {
	topology := &Topology{
		Racks: []Rack{
			{
				ID: "r1",
				Nodes: []Node{
					{
						ID: "big-node",
						NUMAs: []NUMA{
							{
								ID: "big-u0",
								Islands: []Island{
									{ID: "big-i0", GPUs: gpuRange("big", 8)},
									{ID: "big-i1", GPUs: gpuRange("big-b", 8)},
								},
							},
						},
					},
					flatNode("full-1", 8),
					flatNode("full-2", 8),
				},
			},
			{
				ID: "r2",
				Nodes: []Node{
					flatNode("other-1", 8),
					flatNode("other-2", 8),
				},
			},
		},
	}
	if err := topology.Normalize(); err != nil {
		t.Fatal(err)
	}

	job8 := makeJob("eight", 8, 8, 1, 10, AnyTopology)
	allocation, err := PlanGang(topology, job8, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(allocation.NodeIDs) != 1 {
		t.Fatalf("8-GPU worker should use one node, got %v", allocation.NodeIDs)
	}
	if allocation.NodeIDs[0] == "big-node" || allocation.Score.FragmentedNodes != 0 {
		t.Fatalf("expected a full 8-GPU node rather than fragmenting big-node: %#v", allocation)
	}

	job16 := makeJob("sixteen", 16, 8, 2, 10, AnyTopology)
	allocation, err = PlanGang(topology, job16, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(allocation.NodeIDs) != 1 || allocation.NodeIDs[0] != "big-node" {
		t.Fatalf("16-GPU gang should compact into the 16-GPU node, got %v", allocation.NodeIDs)
	}

	// Two nodes are mandatory here; both should come from one rack.
	rackTopology := makeTopology(2, 2, 1, 1, 8)
	job16 = makeJob("rack-prefer", 16, 8, 2, 10, AnyTopology)
	allocation, err = PlanGang(rackTopology, job16, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(allocation.RackIDs) != 1 {
		t.Fatalf("cross-node gang should prefer a single rack, got %v", allocation.RackIDs)
	}
}

func gpuRange(prefix string, count int) []GPU {
	gpus := make([]GPU, 0, count)
	for i := 0; i < count; i++ {
		gpus = append(gpus, GPU{
			ID:          fmt.Sprintf("%s-g%d", prefix, i),
			MemoryMiB:   81920,
			NICAffinity: []string{prefix + "-rdma"},
		})
	}
	return gpus
}

func flatNode(id string, gpus int) Node {
	return Node{
		ID: id,
		NUMAs: []NUMA{
			{
				ID: id + "-u",
				Islands: []Island{
					{ID: id + "-i", GPUs: gpuRange(id, gpus)},
				},
			},
		},
	}
}

func TestPreemptionEvictsWholeGangWithinBudget(t *testing.T) {
	topology := makeTopology(1, 2, 1, 1, 8)
	scheduler, err := NewScheduler(topology, WithPreemptionBudget(16))
	if err != nil {
		t.Fatal(err)
	}
	low := makeJob("low", 16, 8, 2, 1, AnyTopology)
	low.CheckpointAge = 1
	if err := scheduler.Submit(low); err != nil {
		t.Fatal(err)
	}
	report := scheduler.Schedule()
	if len(report.Decisions) != 1 || report.Decisions[0].Action != DecisionScheduled {
		t.Fatalf("low-priority gang should be scheduled first: %#v", report.Decisions)
	}

	high := makeJob("high", 8, 8, 1, 100, AnyTopology)
	if err := scheduler.Submit(high); err != nil {
		t.Fatal(err)
	}
	report = scheduler.Schedule()
	if len(report.Decisions) != 1 {
		t.Fatalf("expected one high-priority decision, got %#v", report.Decisions)
	}
	decision := report.Decisions[0]
	if decision.Action != DecisionPreempted {
		t.Fatalf("expected preemption, got %#v", decision)
	}
	if len(decision.Victims) != 1 || decision.Victims[0] != "low" {
		t.Fatalf("the whole distributed victim must be evicted: %#v", decision.Victims)
	}
	if decision.PreemptionCost != 16 {
		t.Fatalf("expected 16 GPU-hours sink cost, got %v", decision.PreemptionCost)
	}
	lowInfo, _ := scheduler.Job("low")
	if lowInfo.Status != JobPreempted || lowInfo.Allocation != nil {
		t.Fatalf("victim gang was not removed atomically: %#v", lowInfo)
	}
	highInfo, _ := scheduler.Job("high")
	if highInfo.Status != JobRunning || len(highInfo.Allocation.GPUIDs) != 8 {
		t.Fatalf("high-priority gang was not fully placed: %#v", highInfo)
	}
	if len(scheduler.Occupancy()) != 8 {
		t.Fatalf("orphan victim GPUs remain occupied: %#v", scheduler.Occupancy())
	}
}

func TestPreemptionRejectedOverSunkCostBudget(t *testing.T) {
	topology := makeTopology(1, 2, 1, 1, 8)
	scheduler, err := NewScheduler(topology, WithPreemptionBudget(10))
	if err != nil {
		t.Fatal(err)
	}
	low := makeJob("low", 16, 8, 2, 1, AnyTopology)
	low.CheckpointAge = 1
	if err := scheduler.Submit(low); err != nil {
		t.Fatal(err)
	}
	scheduler.Schedule()

	high := makeJob("high", 8, 8, 1, 100, AnyTopology)
	if err := scheduler.Submit(high); err != nil {
		t.Fatal(err)
	}
	report := scheduler.Schedule()
	decision := report.Decisions[0]
	if decision.Action != DecisionWaiting {
		t.Fatalf("over-budget preemption must not execute: %#v", decision)
	}
	if !errors.Is(decision.Error, ErrPreemptionBudgetExceeded) {
		t.Fatalf("expected budget error, got %v", decision.Error)
	}
	if decision.MinimumPreemptionCost != 16 {
		t.Fatalf("expected minimum feasible cost 16, got %v", decision.MinimumPreemptionCost)
	}
	lowInfo, _ := scheduler.Job("low")
	if lowInfo.Status != JobRunning || len(lowInfo.Allocation.GPUIDs) != 16 {
		t.Fatalf("low-priority victim was disturbed despite budget rejection: %#v", lowInfo)
	}
	highInfo, _ := scheduler.Job("high")
	if highInfo.Status != JobPending || highInfo.Allocation != nil {
		t.Fatalf("high-priority job should wait as a gang: %#v", highInfo)
	}

	report = scheduler.ScheduleWithBudget(16)
	if len(report.Decisions) != 1 || report.Decisions[0].Action != DecisionPreempted {
		t.Fatalf("exact budget boundary should permit preemption: %#v", report.Decisions)
	}
}

func TestPreemptionCascadesWholeVictimGangs(t *testing.T) {
	topology := makeTopology(1, 3, 1, 1, 8)
	scheduler, err := NewScheduler(topology, WithPreemptionBudget(8))
	if err != nil {
		t.Fatal(err)
	}
	small := makeJob("small", 8, 8, 1, 1, AnyTopology)
	small.CheckpointAge = 0.5
	distributed := makeJob("distributed", 16, 8, 2, 2, AnyTopology)
	distributed.CheckpointAge = 0.25
	for _, job := range []Job{small, distributed} {
		if err := scheduler.Submit(job); err != nil {
			t.Fatal(err)
		}
	}
	scheduler.Schedule()

	wide := makeJob("wide", 24, 8, 3, 100, AnyTopology)
	if err := scheduler.Submit(wide); err != nil {
		t.Fatal(err)
	}
	report := scheduler.Schedule()
	decision := report.Decisions[0]
	if decision.Action != DecisionPreempted {
		t.Fatalf("expected cascading preemption: %#v", decision)
	}
	if len(decision.Victims) != 2 || decision.PreemptionCost != 8 {
		t.Fatalf("expected both complete victim gangs at 8 GPU-hours: %#v", decision)
	}
	for _, id := range []string{"small", "distributed"} {
		info, _ := scheduler.Job(id)
		if info.Status != JobPreempted || info.Allocation != nil {
			t.Fatalf("victim %s was not evicted as one gang: %#v", id, info)
		}
	}
	if len(scheduler.Occupancy()) != 24 {
		t.Fatalf("expected exactly the 24 high-priority GPUs to remain occupied: %#v", scheduler.Occupancy())
	}
}

func TestReservationPreventsBackfillFromStealingReservedSlots(t *testing.T) {
	topology := &Topology{
		Racks: []Rack{{
			ID: "r",
			Nodes: []Node{
				{ID: "n1", NUMAs: []NUMA{{ID: "n1-u", Islands: []Island{{ID: "n1-i", GPUs: gpuRange("n1", 8)}}}}},
				{ID: "n2", NUMAs: []NUMA{{ID: "n2-u", Islands: []Island{{ID: "n2-i", GPUs: gpuRange("n2", 8)}}}}},
				{ID: "n3", NUMAs: []NUMA{{ID: "n3-u", Islands: []Island{{ID: "n3-i", GPUs: gpuRange("n3", 4)}}}}},
			},
		}},
	}
	if err := topology.Normalize(); err != nil {
		t.Fatal(err)
	}
	scheduler, err := NewScheduler(
		topology,
		WithPreemptionBudget(0),
		WithBackfillLimits(4, 2),
	)
	if err != nil {
		t.Fatal(err)
	}
	anchor := makeJob("anchor", 8, 8, 1, 1, AnyTopology)
	anchor.CheckpointAge = 1 // 8 GPU-hours, unaffordable at budget zero.
	if err := scheduler.Submit(anchor); err != nil {
		t.Fatal(err)
	}
	scheduler.Schedule()

	high := makeJob("high", 16, 8, 2, 100, AnyTopology)
	if err := scheduler.Submit(high); err != nil {
		t.Fatal(err)
	}
	report := scheduler.Schedule()
	if report.Decisions[0].Action != DecisionWaiting {
		t.Fatalf("high gang should wait: %#v", report.Decisions)
	}
	reservation, ok := scheduler.Reservation("high")
	if !ok || len(reservation.GPUIDs) != 8 {
		t.Fatalf("expected 8 free GPUs to be pinned for high: %#v", reservation)
	}

	big := makeJob("big", 8, 8, 1, 10, AnyTopology)
	big.RuntimeHours = 1
	slow := makeJob("slow", 4, 4, 1, 10, AnyTopology)
	slow.RuntimeHours = 5
	short := makeJob("short", 4, 4, 1, 10, AnyTopology)
	short.RuntimeHours = 1
	for _, job := range []Job{big, slow, short} {
		if err := scheduler.Submit(job); err != nil {
			t.Fatal(err)
		}
	}
	report = scheduler.Schedule()

	actions := make(map[string]DecisionAction)
	for _, decision := range report.Decisions {
		actions[decision.JobID] = decision.Action
	}
	if actions["big"] != DecisionBackfillDenied {
		t.Fatalf("oversized backfill should be denied: %#v", actions)
	}
	if actions["slow"] != DecisionBackfillDenied {
		t.Fatalf("long backfill should be denied: %#v", actions)
	}
	if actions["short"] != DecisionBackfilled {
		t.Fatalf("short safe backfill should run: %#v", actions)
	}
	shortInfo, _ := scheduler.Job("short")
	if shortInfo.Status != JobRunning {
		t.Fatalf("short job should be running: %#v", shortInfo)
	}
	for _, gpuID := range shortInfo.Allocation.GPUIDs {
		if gpuID >= "n2-" && gpuID < "n3-" {
			t.Fatalf("backfill stole a reserved n2 slot: %s", gpuID)
		}
	}

	intruder := makeJob("intruder", 4, 4, 1, 10, AnyTopology)
	intruder.RuntimeHours = 1
	if err := scheduler.Submit(intruder); err != nil {
		t.Fatal(err)
	}
	scheduler.Schedule()
	intruderInfo, _ := scheduler.Job("intruder")
	if intruderInfo.Status != JobPending || intruderInfo.Allocation != nil {
		t.Fatalf("reserved n2 slots were stolen by a later job: %#v", intruderInfo)
	}

	if err := scheduler.Complete("anchor"); err != nil {
		t.Fatal(err)
	}
	report = scheduler.Schedule()
	if len(report.Decisions) == 0 || report.Decisions[0].JobID != "high" ||
		report.Decisions[0].Action != DecisionScheduled {
		t.Fatalf("head-of-line job should start once the anchor releases capacity: %#v", report.Decisions)
	}
	if _, ok := scheduler.Reservation("high"); ok {
		t.Fatal("reservation should be cleared after the head-of-line job starts")
	}
}

func TestSameRackHardConstraint(t *testing.T) {
	topology := makeTopology(2, 2, 1, 1, 8)
	job := makeJob("same-rack", 16, 8, 2, 10, SameRack)
	allocation, err := PlanGang(topology, job, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(allocation.RackIDs) != 1 {
		t.Fatalf("SAME_RACK allocation used multiple racks: %v", allocation.RackIDs)
	}
}

func TestMinimumSwitchHopTieBreaker(t *testing.T) {
	topology := &Topology{
		Racks: []Rack{{
			ID: "r",
			Nodes: []Node{
				flatNode("n1", 8),
				flatNode("n2", 8),
				flatNode("n3", 8),
				flatNode("n4", 8),
			},
		}},
	}
	topology.Racks[0].Nodes[0].SwitchID = "tor-a"
	topology.Racks[0].Nodes[1].SwitchID = "tor-a"
	topology.Racks[0].Nodes[2].SwitchID = "tor-b"
	topology.Racks[0].Nodes[3].SwitchID = "tor-b"
	if err := topology.Normalize(); err != nil {
		t.Fatal(err)
	}

	job := makeJob("switch-aware", 16, 8, 2, 10, AnyTopology)
	allocation, err := PlanGang(topology, job, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(allocation.NodeIDs) != 2 {
		t.Fatalf("expected two nodes, got %v", allocation.NodeIDs)
	}
	if allocation.NodeIDs[0] != "n1" || allocation.NodeIDs[1] != "n2" {
		t.Fatalf("expected the one-hop switch pair, got %v", allocation.NodeIDs)
	}
}

func TestCheckpointAgeUsesAllocatedGPUs(t *testing.T) {
	job := Job{ID: "cost", TotalGPUs: 16, GPUsPerWorker: 8, MinWorkers: 2, CheckpointAge: 1.5}
	if got := job.SunkGPUHours(job.TotalGPUs); got != 24 {
		t.Fatalf("expected 24 GPU-hours, got %v", got)
	}
}
