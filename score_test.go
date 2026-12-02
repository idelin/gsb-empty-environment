package affinity_test

import "testing"

import "prescreen.local/ps-cff52e62a0"

// TestMultiWeightScoringDecisive verifies that weighted sums, not raw peer
// counts, decide the winner: a single heavy-weight match (weight 100) beats
// five light-weight matches (weight 1), and normalization maps the winner to
// 100.
func TestMultiWeightScoringDecisive(t *testing.T) {
	cluster := &affinity.Cluster{
		Nodes: []affinity.Node{
			zoneNode("node-A", "zA"),
			zoneNode("node-B", "zB"),
			zoneNode("node-C", "zC"),
		},
	}
	cluster.Pods = append(cluster.Pods,
		activePod("gold-1", "default", "node-A", labelMap("tier", "gold"), nil),
	)
	for index := 0; index < 5; index++ {
		cluster.Pods = append(cluster.Pods,
			activePod("silver-"+string(rune('a'+index)), "default", "node-B", labelMap("tier", "silver"), nil),
		)
	}
	sched := affinity.NewScheduler(cluster)
	scored := &affinity.Pod{
		Name: "weighted", Namespace: "default", Labels: labelMap("app", "scored"),
		Affinity: &affinity.Affinity{
			PodAffinity: &affinity.PodAffinity{
				PreferredDuringSchedulingIgnoredDuringExecution: []affinity.WeightedPodAffinityTerm{
					{
						Weight:          100,
						PodAffinityTerm: affinity.PodAffinityTerm{LabelSelector: affinity.NewLabelSelector(labelMap("tier", "gold")), TopologyKey: "zone"},
					},
					{
						Weight:          1,
						PodAffinityTerm: affinity.PodAffinityTerm{LabelSelector: affinity.NewLabelSelector(labelMap("tier", "silver")), TopologyKey: "zone"},
					},
				},
			},
		},
	}

	if raw := sched.RawScore(scored, "node-A"); raw != 100 {
		t.Errorf("RawScore node-A = %d, want 100", raw)
	}
	if raw := sched.RawScore(scored, "node-B"); raw != 5 {
		t.Errorf("RawScore node-B = %d, want 5", raw)
	}
	if raw := sched.RawScore(scored, "node-C"); raw != 0 {
		t.Errorf("RawScore node-C = %d, want 0", raw)
	}
	if score := sched.Score(scored, "node-A"); score != 100 {
		t.Errorf("normalized Score node-A = %d, want 100", score)
	}
	if score := sched.Score(scored, "node-B"); score != 5 {
		t.Errorf("normalized Score node-B = %d, want 5", score)
	}
	if score := sched.Score(scored, "node-C"); score != 0 {
		t.Errorf("normalized Score node-C = %d, want 0", score)
	}

	// Preferred terms never filter: the conflict-heavy node stays eligible.
	if result := sched.Filter(scored, "node-A"); !result.Eligible {
		t.Fatalf("preferred rules must not reject nodes: %+v", result.Rejections)
	}

	placement, err := sched.Schedule(scored)
	if err != nil {
		t.Fatalf("Schedule: %v", err)
	}
	if placement.Node != "node-A" || placement.Score != 100 {
		t.Fatalf("expected weighted winner node-A with score 100, got %s score %d", placement.Node, placement.Score)
	}
}

// TestWeightedSumComposition checks that several terms compose additively and
// the weighted total can overcome a larger unweighted peer count.
func TestWeightedSumComposition(t *testing.T) {
	cluster := &affinity.Cluster{
		Nodes: []affinity.Node{zoneNode("X", "zX"), zoneNode("Y", "zY")},
	}
	cluster.Pods = append(cluster.Pods,
		activePod("gx1", "default", "X", labelMap("kind", "gold"), nil),
		activePod("gx2", "default", "X", labelMap("kind", "gold"), nil),
	)
	for index := 0; index < 3; index++ {
		cluster.Pods = append(cluster.Pods, activePod("sx"+string(rune('1'+index)), "default", "X", labelMap("kind", "silver"), nil))
	}
	cluster.Pods = append(cluster.Pods, activePod("gy1", "default", "Y", labelMap("kind", "gold"), nil))
	for index := 0; index < 100; index++ {
		cluster.Pods = append(cluster.Pods, activePod("sy"+string(rune('a'+index%26))+string(rune('0'+index/26)), "default", "Y", labelMap("kind", "silver"), nil))
	}
	sched := affinity.NewScheduler(cluster)
	pod := &affinity.Pod{
		Name: "composed", Namespace: "default",
		Affinity: &affinity.Affinity{PodAffinity: &affinity.PodAffinity{
			PreferredDuringSchedulingIgnoredDuringExecution: []affinity.WeightedPodAffinityTerm{
				{Weight: 100, PodAffinityTerm: affinity.PodAffinityTerm{
					LabelSelector: affinity.NewLabelSelector(labelMap("kind", "gold")), TopologyKey: "zone"}},
				{Weight: 1, PodAffinityTerm: affinity.PodAffinityTerm{
					LabelSelector: affinity.NewLabelSelector(labelMap("kind", "silver")), TopologyKey: "zone"}},
			},
		}},
	}
	// X: 2*100 + 3*1 = 203 ; Y: 1*100 + 100*1 = 200.
	if raw := sched.RawScore(pod, "X"); raw != 203 {
		t.Errorf("RawScore X = %d, want 203", raw)
	}
	if raw := sched.RawScore(pod, "Y"); raw != 200 {
		t.Errorf("RawScore Y = %d, want 200", raw)
	}
	scores := sched.ScoreNodes(pod)
	byNode := map[string]affinity.NodeScore{}
	for _, entry := range scores {
		byNode[entry.Node] = entry
	}
	if byNode["X"].Score != 100 || byNode["Y"].Score != 0 {
		t.Errorf("normalized scores = X:%d Y:%d, want X:100 Y:0", byNode["X"].Score, byNode["Y"].Score)
	}
	placement, err := sched.Schedule(pod)
	if err != nil {
		t.Fatalf("Schedule: %v", err)
	}
	if placement.Node != "X" {
		t.Fatalf("weighted composition must pick X, got %s", placement.Node)
	}
}

// TestPreferredAntiAffinityScoring verifies negative weighted contributions are
// normalized so that emptier topology domains score higher.
func TestPreferredAntiAffinityScoring(t *testing.T) {
	cluster := &affinity.Cluster{
		Nodes: []affinity.Node{zoneNode("busy-node", "z1"), zoneNode("quiet-node", "z2")},
		Pods: []affinity.Pod{
			activePod("noisy", "default", "busy-node", labelMap("app", "busy"), nil),
		},
	}
	sched := affinity.NewScheduler(cluster)
	pod := &affinity.Pod{
		Name: "spreader", Namespace: "default", Labels: labelMap("app", "spreader"),
		Affinity: &affinity.Affinity{PodAntiAffinity: &affinity.PodAntiAffinity{
			PreferredDuringSchedulingIgnoredDuringExecution: []affinity.WeightedPodAffinityTerm{{
				Weight: 100,
				PodAffinityTerm: affinity.PodAffinityTerm{
					LabelSelector: affinity.NewLabelSelector(labelMap("app", "busy")),
					TopologyKey:   "zone",
				},
			}},
		}},
	}
	if raw := sched.RawScore(pod, "busy-node"); raw != -100 {
		t.Errorf("busy raw = %d, want -100", raw)
	}
	if raw := sched.RawScore(pod, "quiet-node"); raw != 0 {
		t.Errorf("quiet raw = %d, want 0", raw)
	}
	if score := sched.Score(pod, "busy-node"); score != 0 {
		t.Errorf("busy normalized = %d, want 0", score)
	}
	if score := sched.Score(pod, "quiet-node"); score != 100 {
		t.Errorf("quiet normalized = %d, want 100", score)
	}
	placement, err := sched.Schedule(pod)
	if err != nil {
		t.Fatalf("Schedule: %v", err)
	}
	if placement.Node != "quiet-node" {
		t.Fatalf("preferred anti must route to quiet-node, got %s", placement.Node)
	}
}

// TestNormalizeScoresTable locks the normalization contract, including equal
// raw scores and negative ranges.
func TestNormalizeScoresTable(t *testing.T) {
	cases := []struct {
		name string
		raw  map[string]int
		want map[string]int
	}{
		{"linear", map[string]int{"a": 0, "b": 50, "c": 100}, map[string]int{"a": 0, "b": 50, "c": 100}},
		{"negative range", map[string]int{"busy": -100, "clean": 0}, map[string]int{"busy": 0, "clean": 100}},
		{"equal scores tie at top", map[string]int{"x": 3, "y": 3}, map[string]int{"x": 100, "y": 100}},
		{"single node", map[string]int{"only": 7}, map[string]int{"only": 100}},
		{"empty", map[string]int{}, map[string]int{}},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got := affinity.NormalizeScores(tc.raw)
			if len(got) != len(tc.want) {
				t.Fatalf("got %v, want %v", got, tc.want)
			}
			for node, wantScore := range tc.want {
				if got[node] != wantScore {
					t.Errorf("node %s score = %d, want %d (full: %v)", node, got[node], wantScore, got)
				}
			}
		})
	}
}

// TestPreferredTermOnKeylessNodeContributesZero ensures preferred terms do not
// crash or score nodes lacking the topology key.
func TestPreferredTermOnKeylessNode(t *testing.T) {
	cluster := &affinity.Cluster{
		Nodes: []affinity.Node{
			zoneNode("zoned", "z1"),
			{Name: "keyless", Labels: labelMap("role", "worker")},
		},
		Pods: []affinity.Pod{
			activePod("peer", "default", "zoned", labelMap("app", "p"), nil),
		},
	}
	sched := affinity.NewScheduler(cluster)
	pod := &affinity.Pod{
		Name: "p", Namespace: "default",
		Affinity: &affinity.Affinity{PodAffinity: &affinity.PodAffinity{
			PreferredDuringSchedulingIgnoredDuringExecution: []affinity.WeightedPodAffinityTerm{{
				Weight: 10,
				PodAffinityTerm: affinity.PodAffinityTerm{
					LabelSelector: affinity.NewLabelSelector(labelMap("app", "p")),
					TopologyKey:   "zone",
				},
			}},
		}},
	}
	if raw := sched.RawScore(pod, "keyless"); raw != 0 {
		t.Errorf("keyless preferred raw = %d, want 0", raw)
	}
	if raw := sched.RawScore(pod, "zoned"); raw != 10 {
		t.Errorf("zoned preferred raw = %d, want 10", raw)
	}
}
