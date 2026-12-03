package autoscaler

import (
	"testing"
	"time"
)

func pod(name, app string, cpu, mem int64) Pod {
	return Pod{
		Name:       name,
		Namespace:  "default",
		Labels:     map[string]string{"app": app},
		Requests:   Resources{CPU: cpu, Memory: mem},
		Controller: ControllerReplicaSet,
	}
}

func scheduledPod(name, app string, cpu, mem int64) Pod {
	p := pod(name, app, cpu, mem)
	p.Phase = PodRunning
	return p
}

func group(name string, cpu, mem int64, max int, price float64) NodeGroup {
	return NodeGroup{
		Name:         name,
		MaxSize:      max,
		PricePerNode: price,
		Template: NodeTemplate{
			Allocatable: Resources{CPU: cpu, Memory: mem},
		},
	}
}

func TestScaleUpExpanderSelection(t *testing.T) {
	pending := []Pod{
		{Name: "a", Namespace: "default", Requests: Resources{CPU: 2, Memory: 4}},
		{Name: "b", Namespace: "default", Requests: Resources{CPU: 2, Memory: 4}},
		{Name: "c", Namespace: "default", Requests: Resources{CPU: 2, Memory: 4}},
	}
	cluster := Cluster{
		NodeGroups: []NodeGroup{
			group("small", 2, 4, 10, 1),
			group("big", 4, 8, 10, 2),
		},
	}

	optimal, err := PlanScaleUp(cluster, pending, ScaleUpOptions{Expander: ExpanderOptimal})
	if err != nil {
		t.Fatal(err)
	}
	if !optimal.Feasible || optimal.NodeGroup != "big" || optimal.NodesToAdd != 2 {
		t.Fatalf("optimal plan = %+v, want big with 2 nodes", optimal)
	}

	waste, err := PlanScaleUp(cluster, pending, ScaleUpOptions{Expander: ExpanderLeastWaste})
	if err != nil {
		t.Fatal(err)
	}
	if !waste.Feasible || waste.NodeGroup != "small" || waste.NodesToAdd != 3 {
		t.Fatalf("least-waste plan = %+v, want small with 3 nodes", waste)
	}

	price, err := PlanScaleUp(cluster, pending, ScaleUpOptions{Expander: ExpanderPrice})
	if err != nil {
		t.Fatal(err)
	}
	if !price.Feasible || price.NodeGroup != "small" || price.NodesToAdd != 3 {
		t.Fatalf("price plan = %+v, want small with 3 nodes", price)
	}
}

func TestScaleUpMixedBinPacking(t *testing.T) {
	pending := []Pod{
		{Name: "large", Namespace: "default", Requests: Resources{CPU: 4, Memory: 4}},
		{Name: "medium", Namespace: "default", Requests: Resources{CPU: 2, Memory: 4}},
		{Name: "wide", Namespace: "default", Requests: Resources{CPU: 3, Memory: 6}},
	}
	cluster := Cluster{NodeGroups: []NodeGroup{group("box", 6, 10, 4, 1)}}
	plan, err := PlanScaleUp(cluster, pending, ScaleUpOptions{Expander: ExpanderOptimal})
	if err != nil {
		t.Fatal(err)
	}
	if !plan.Feasible || plan.NodesToAdd != 2 {
		t.Fatalf("mixed packing plan = %+v, want 2 nodes", plan)
	}
	if len(plan.Placements) != 3 {
		t.Fatalf("got %d placements, want 3", len(plan.Placements))
	}
}

func TestScaleUpEquivalentBatchAndAntiAffinity(t *testing.T) {
	pending := make([]Pod, 0, 100)
	for i := 0; i < 100; i++ {
		pending = append(pending, Pod{Name: "p" + itoa(i), Namespace: "default", Requests: Resources{CPU: 1, Memory: 2}})
	}
	cluster := Cluster{NodeGroups: []NodeGroup{group("batch", 4, 8, 100, 1)}}
	plan, err := PlanScaleUp(cluster, pending, ScaleUpOptions{Expander: ExpanderOptimal})
	if err != nil {
		t.Fatal(err)
	}
	if !plan.Feasible || plan.NodesToAdd != 25 {
		t.Fatalf("batch plan = %+v, want 25 nodes", plan)
	}

	anti := make([]Pod, 5)
	for i := range anti {
		anti[i] = Pod{
			Name:      "anti" + itoa(i),
			Namespace: "default",
			Labels:    map[string]string{"app": "spread"},
			Requests:  Resources{CPU: 1, Memory: 1},
			PodAntiAffinity: []PodAffinityTerm{{
				LabelSelector: LabelSelector{MatchLabels: map[string]string{"app": "spread"}},
				TopologyKey:   "kubernetes.io/hostname",
			}},
		}
	}
	cluster = Cluster{NodeGroups: []NodeGroup{group("anti", 8, 8, 20, 1)}}
	plan, err = PlanScaleUp(cluster, anti, ScaleUpOptions{Expander: ExpanderOptimal})
	if err != nil {
		t.Fatal(err)
	}
	if !plan.Feasible || plan.NodesToAdd != 5 {
		t.Fatalf("anti-affinity plan = %+v, want 5 nodes", plan)
	}
}

func TestScaleUpZoneTaintAndMaxSize(t *testing.T) {
	zones := []NodeGroup{
		{
			Name:    "zone-a",
			MaxSize: 3,
			Template: NodeTemplate{
				Allocatable: Resources{CPU: 2, Memory: 4},
				Zone:        "zone-a",
			},
		},
		{
			Name:    "zone-b",
			MaxSize: 3,
			Template: NodeTemplate{
				Allocatable: Resources{CPU: 2, Memory: 4},
				Zone:        "zone-b",
				Taints:      []Taint{{Key: "dedicated", Value: "b", Effect: TaintNoSchedule}},
			},
		},
	}
	p := Pod{
		Name:         "zoned",
		Namespace:    "default",
		Requests:     Resources{CPU: 1, Memory: 2},
		NodeSelector: map[string]string{"topology.kubernetes.io/zone": "zone-b"},
		Tolerations:  []Toleration{{Key: "dedicated", Operator: "Equal", Value: "b", Effect: TaintNoSchedule}},
	}
	plan, err := PlanScaleUp(Cluster{NodeGroups: zones}, []Pod{p}, ScaleUpOptions{})
	if err != nil {
		t.Fatal(err)
	}
	if !plan.Feasible || plan.NodeGroup != "zone-b" || plan.NodesToAdd != 1 {
		t.Fatalf("zone plan = %+v, want zone-b 1 node", plan)
	}
	if got := plan.NewNodes[0].Labels["topology.kubernetes.io/zone"]; got != "zone-b" {
		t.Fatalf("new node zone = %q, want zone-b", got)
	}

	blocked := Pod{
		Name:            "untolerated",
		Namespace:       "default",
		Requests:        Resources{CPU: 1, Memory: 2},
		PodAntiAffinity: nil,
	}
	plan, err = PlanScaleUp(Cluster{NodeGroups: []NodeGroup{zones[1]}}, []Pod{blocked}, ScaleUpOptions{})
	if err != nil {
		t.Fatal(err)
	}
	if plan.Feasible || len(plan.Rejections) != 1 {
		t.Fatalf("untolerated plan = %+v, want skipped by pending filter", plan)
	}

	many := make([]Pod, 10)
	for i := range many {
		many[i] = Pod{Name: "m" + itoa(i), Namespace: "default", Requests: Resources{CPU: 1, Memory: 1}}
	}
	plan, err = PlanScaleUp(Cluster{NodeGroups: []NodeGroup{group("tiny", 2, 4, 2, 1)}}, many, ScaleUpOptions{})
	if err != nil {
		t.Fatal(err)
	}
	if plan.Feasible || plan.NodesToAdd != 2 {
		t.Fatalf("max-size plan = %+v, want partial 2 nodes", plan)
	}
}

func TestScaleUpDemandAwareZoneSelection(t *testing.T) {
	g := NodeGroup{
		Name:    "multi-zone",
		MaxSize: 4,
		Zones:   []string{"zone-a", "zone-b"},
		Template: NodeTemplate{
			Allocatable: Resources{CPU: 2, Memory: 4},
		},
	}
	p := Pod{
		Name:         "needs-b",
		Namespace:    "default",
		Requests:     Resources{CPU: 1, Memory: 1},
		NodeSelector: map[string]string{"topology.kubernetes.io/zone": "zone-b"},
	}
	plan, err := PlanScaleUp(Cluster{NodeGroups: []NodeGroup{g}}, []Pod{p}, ScaleUpOptions{})
	if err != nil {
		t.Fatal(err)
	}
	if !plan.Feasible || plan.NodesToAdd != 1 {
		t.Fatalf("zone demand plan = %+v, want one node", plan)
	}
	if zone := plan.NewNodes[0].Labels["topology.kubernetes.io/zone"]; zone != "zone-b" {
		t.Fatalf("new node chose zone %q, want zone-b", zone)
	}
}

func TestScaleDownReplayConflict(t *testing.T) {
	antiPod := func(name string, cpu int64, node string) Pod {
		return Pod{
			Name:       name,
			Namespace:  "default",
			Phase:      PodRunning,
			NodeName:   node,
			Labels:     map[string]string{"app": "web"},
			Requests:   Resources{CPU: cpu, Memory: 1},
			Controller: ControllerReplicaSet,
			PodAntiAffinity: []PodAffinityTerm{{
				LabelSelector: LabelSelector{MatchLabels: map[string]string{"app": "web"}},
				TopologyKey:   "kubernetes.io/hostname",
			}},
		}
	}
	cluster := Cluster{
		Nodes: []Node{
			{Name: "n1", Allocatable: Resources{CPU: 10, Memory: 10}, Labels: map[string]string{"kubernetes.io/hostname": "n1"}, Pods: []Pod{antiPod("a", 2, "n1")}},
			{Name: "n2", Allocatable: Resources{CPU: 10, Memory: 10}, Labels: map[string]string{"kubernetes.io/hostname": "n2"}, Pods: []Pod{antiPod("b", 8, "n2")}},
		},
	}
	plan, err := PlanScaleDown(cluster, time.Time{}, ScaleDownOptions{
		CPUUtilizationThreshold:    0.5,
		MemoryUtilizationThreshold: 0.5,
		Candidates:                 []string{"n1"},
	})
	if err != nil {
		t.Fatal(err)
	}
	if plan.Feasible || len(plan.Candidates) != 0 {
		t.Fatalf("replay should conflict, got %+v", plan)
	}
	found := false
	for _, b := range plan.Blocked {
		if b.Node == "n1" && b.Reason == BlockReplayConflict {
			found = true
		}
	}
	if !found {
		t.Fatalf("expected replay conflict block, got %+v", plan.Blocked)
	}
}

func TestScaleDownGuardsAndDaemonSetExclusion(t *testing.T) {
	base := func(name string, pods ...Pod) Node {
		n := Node{Name: name, Allocatable: Resources{CPU: 10, Memory: 10}, Labels: map[string]string{"kubernetes.io/hostname": name}}
		for i := range pods {
			if pods[i].NodeName == "" {
				pods[i].NodeName = name
			}
			if pods[i].Phase == "" {
				pods[i].Phase = PodRunning
			}
			n.Pods = append(n.Pods, pods[i])
		}
		return n
	}
	run := func(p Pod, name string) Pod {
		p.Phase = PodRunning
		p.NodeName = name
		return p
	}

	t.Run("local storage", func(t *testing.T) {
		ls := run(pod("ls", "x", 1, 1), "n1")
		ls.LocalStorage = true
		cluster := Cluster{Nodes: []Node{base("n1", ls)}}
		plan, _ := PlanScaleDown(cluster, time.Time{}, ScaleDownOptions{Candidates: []string{"n1"}})
		if plan.Feasible {
			t.Fatalf("local storage node must be blocked: %+v", plan)
		}
	})

	t.Run("orphan", func(t *testing.T) {
		orphan := run(pod("orphan", "x", 1, 1), "n1")
		orphan.Controller = ""
		cluster := Cluster{Nodes: []Node{base("n1", orphan)}}
		plan, _ := PlanScaleDown(cluster, time.Time{}, ScaleDownOptions{Candidates: []string{"n1"}})
		if plan.Feasible {
			t.Fatalf("orphan pod node must be blocked: %+v", plan)
		}
	})

	t.Run("pdb", func(t *testing.T) {
		p1 := run(pod("one", "db", 2, 2), "n1")
		p2 := run(pod("two", "db", 2, 2), "n2")
		cluster := Cluster{
			Nodes: []Node{base("n1", p1), base("n2", p2)},
			PDBs: []PodDisruptionBudget{{
				Name:         "db-budget",
				MinAvailable: 2,
				Selector:     LabelSelector{MatchLabels: map[string]string{"app": "db"}},
			}},
		}
		plan, _ := PlanScaleDown(cluster, time.Time{}, ScaleDownOptions{Candidates: []string{"n1"}})
		if plan.Feasible {
			t.Fatalf("PDB must block eviction: %+v", plan)
		}
	})

	t.Run("daemonset ignored", func(t *testing.T) {
		ds := run(pod("ds", "system", 9, 9), "n1")
		ds.DaemonSet = true
		cluster := Cluster{Nodes: []Node{base("n1", ds), base("n2")}}
		plan, _ := PlanScaleDown(cluster, time.Time{}, ScaleDownOptions{Candidates: []string{"n1"}})
		if !plan.Feasible {
			t.Fatalf("DaemonSet-only node should scale down: %+v", plan)
		}
	})
}

func TestScaleDownCooldownAndUnneededTime(t *testing.T) {
	cluster := Cluster{Nodes: []Node{
		{Name: "idle", Allocatable: Resources{CPU: 10, Memory: 10}, Labels: map[string]string{"kubernetes.io/hostname": "idle"}},
		{Name: "busy", Allocatable: Resources{CPU: 10, Memory: 10}, Labels: map[string]string{"kubernetes.io/hostname": "busy"}, Pods: []Pod{
			{Name: "hold", Namespace: "default", Phase: PodRunning, NodeName: "busy", Requests: Resources{CPU: 9, Memory: 9}, Controller: ControllerReplicaSet},
		}},
	}}
	state := NewCooldownState()
	start := time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)
	state.RecordScaleUp(start)
	opts := ScaleDownOptions{
		State:                      state,
		Candidates:                 []string{"idle"},
		CPUUtilizationThreshold:    0.5,
		MemoryUtilizationThreshold: 0.5,
		ScaleDownDelayAfterAdd:     10 * time.Minute,
		UnneededTime:               10 * time.Minute,
	}
	plan, err := PlanScaleDown(cluster, start.Add(5*time.Minute), opts)
	if err != nil {
		t.Fatal(err)
	}
	if plan.Feasible || plan.CooldownEnd.IsZero() {
		t.Fatalf("expected add cooldown, got %+v", plan)
	}
	if want := start.Add(10 * time.Minute); !plan.CooldownEnd.Equal(want) {
		t.Fatalf("cooldown end = %v, want %v", plan.CooldownEnd, want)
	}
	// The first observation started the unneeded timer at t+5m.
	plan, err = PlanScaleDown(cluster, start.Add(15*time.Minute), opts)
	if err != nil {
		t.Fatal(err)
	}
	if !plan.Feasible {
		t.Fatalf("expected eligible scale-down at t+15m: %+v", plan)
	}

	// A node that becomes needed again restarts its unneeded timer.
	state2 := NewCooldownState()
	state2.ObserveNode("idle", true, start)
	state2.ObserveNode("idle", false, start.Add(5*time.Minute))
	state2.ObserveNode("idle", true, start.Add(6*time.Minute))
	opts.State = state2
	opts.ScaleDownDelayAfterAdd = 0
	plan, _ = PlanScaleDown(cluster, start.Add(12*time.Minute), opts)
	if plan.Feasible {
		t.Fatalf("unneeded timer should have restarted: %+v", plan)
	}

	// Scale-up resets all unneeded observations.
	state2.RecordScaleUp(start.Add(8 * time.Minute))
	plan, _ = PlanScaleDown(cluster, start.Add(15*time.Minute), opts)
	if plan.Feasible {
		t.Fatalf("scale-up must reset unneeded timers: %+v", plan)
	}
}

func itoa(v int) string {
	if v == 0 {
		return "0"
	}
	var buf [20]byte
	i := len(buf)
	for v > 0 {
		i--
		buf[i] = byte('0' + v%10)
		v /= 10
	}
	return string(buf[i:])
}

func TestScaleDownPDBMaxUnavailableAndMinSize(t *testing.T) {
	mk := func(name string, group string) Node {
		return Node{
			Name:        name,
			NodeGroup:   group,
			Allocatable: Resources{CPU: 10, Memory: 10},
			Labels:      map[string]string{"kubernetes.io/hostname": name},
		}
	}
	p1 := pod("a", "db", 2, 2)
	p1.Phase, p1.NodeName = PodRunning, "n1"
	p2 := pod("b", "db", 2, 2)
	p2.Phase, p2.NodeName = PodRunning, "n2"
	cluster := Cluster{
		Nodes:      []Node{mk("n1", "db-pool"), mk("n2", "db-pool")},
		NodeGroups: []NodeGroup{{Name: "db-pool", MinSize: 1, MaxSize: 5}},
		PDBs: []PodDisruptionBudget{{
			Name:           "db-budget",
			MaxUnavailable: 1,
			Selector:       LabelSelector{MatchLabels: map[string]string{"app": "db"}},
		}},
	}
	cluster.Nodes[0].Pods = []Pod{p1}
	cluster.Nodes[1].Pods = []Pod{p2}
	plan, _ := PlanScaleDown(cluster, time.Time{}, ScaleDownOptions{Candidates: []string{"n1"}})
	if !plan.Feasible || len(plan.Candidates) != 1 {
		t.Fatalf("maxUnavailable=1 should allow one eviction: %+v", plan)
	}

	// Removing both would leave zero nodes, violating minSize=1. The planner
	// may still remove one node, but the other must be blocked.
	plan, _ = PlanScaleDown(cluster, time.Time{}, ScaleDownOptions{Candidates: []string{"n1", "n2"}})
	if len(plan.Candidates) != 1 {
		t.Fatalf("minSize should allow exactly one removal: %+v", plan)
	}
	found := false
	for _, b := range plan.Blocked {
		if b.Reason == BlockMinGroupSize {
			found = true
		}
	}
	if !found {
		t.Fatalf("expected minSize block, got %+v", plan.Blocked)
	}
}

func TestScaleDownTopologySpreadReplay(t *testing.T) {
	node := func(name, zone string, taints ...Taint) Node {
		return Node{
			Name:        name,
			Allocatable: Resources{CPU: 10, Memory: 10},
			Labels: map[string]string{
				"kubernetes.io/hostname":      name,
				"topology.kubernetes.io/zone": zone,
			},
			Taints: taints,
		}
	}
	mkPod := func(name, nodeName string) Pod {
		return Pod{
			Name:       name,
			Namespace:  "default",
			Phase:      PodRunning,
			NodeName:   nodeName,
			Labels:     map[string]string{"app": "web"},
			Requests:   Resources{CPU: 1, Memory: 1},
			Controller: ControllerReplicaSet,
			TopologySpread: []TopologySpreadConstraint{{
				MaxSkew:           1,
				TopologyKey:       "topology.kubernetes.io/zone",
				WhenUnsatisfiable: "DoNotSchedule",
				LabelSelector:     LabelSelector{MatchLabels: map[string]string{"app": "web"}},
			}},
		}
	}
	p1 := mkPod("p1", "z1")
	p2 := mkPod("p2", "z2")
	p3 := mkPod("p3", "z3")
	kept := node("keep-z1", "z1")
	kept.Pods = []Pod{p1}
	other := node("other-z2", "z2")
	other.Pods = []Pod{p2}
	tainted := node("tainted-z3", "z3", Taint{Key: "no-web", Effect: TaintNoSchedule})
	tainted.Pods = []Pod{p3}
	emptyTainted := node("empty-z4", "z4", Taint{Key: "no-web", Effect: TaintNoSchedule})
	cluster := Cluster{Nodes: []Node{kept, other, tainted, emptyTainted}}
	plan, _ := PlanScaleDown(cluster, time.Time{}, ScaleDownOptions{Candidates: []string{"tainted-z3"}})
	if plan.Feasible {
		t.Fatalf("topology spread should block moving p3 into z1/z2: %+v", plan)
	}
}

func TestPendingFilterReasons(t *testing.T) {
	g := group("ok", 4, 8, 5, 1)
	pods := []Pod{
		{Name: "running", Phase: PodRunning, Requests: Resources{CPU: 1, Memory: 1}},
		{Name: "ds", IsDaemonSet: true, Requests: Resources{CPU: 1, Memory: 1}},
		{Name: "bad-volume", UnschedulableReasons: []string{"volume already bound"}, Requests: Resources{CPU: 1, Memory: 1}},
		{Name: "selector", NodeSelector: map[string]string{"disk": "nvme"}, Requests: Resources{CPU: 1, Memory: 1}},
		{Name: "good", UnschedulableReasons: []string{"node(s) had insufficient resources"}, Requests: Resources{CPU: 1, Memory: 1}},
	}
	accepted, rejected := FilterPendingPods(pods, []NodeGroup{g})
	if len(accepted) != 1 || accepted[0].Name != "good" {
		t.Fatalf("accepted = %+v, want only good", accepted)
	}
	if len(rejected) != 4 {
		t.Fatalf("rejected = %+v, want 4", rejected)
	}
}
