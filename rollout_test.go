package affinity_test

import (
	"errors"
	"testing"

	"prescreen.local/ps-cff52e62a0"
)

// rolloutTerm builds the web anti-affinity term used by both ReplicaSets,
// optionally adding version isolation keys.
func rolloutTerm(matchKeys, mismatchKeys bool) affinity.PodAffinityTerm {
	term := webAntiTerm(nil)
	if matchKeys {
		term.MatchLabelKeys = []string{"version"}
	}
	if mismatchKeys {
		term.MismatchLabelKeys = []string{"version"}
	}
	return term
}

func rolloutAffinity(term affinity.PodAffinityTerm) *affinity.Affinity {
	return &affinity.Affinity{
		PodAntiAffinity: &affinity.PodAntiAffinity{
			RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{term},
		},
	}
}

func rolloutCluster(term affinity.PodAffinityTerm) *affinity.Cluster {
	return &affinity.Cluster{
		Nodes: []affinity.Node{zoneNode("n1", "z1"), zoneNode("n2", "z2")},
		Pods: []affinity.Pod{
			activePod("web-v1-a", "default", "n1", labelMap("app", "web", "version", "v1"), rolloutAffinity(term)),
			activePod("web-v1-b", "default", "n2", labelMap("app", "web", "version", "v1"), rolloutAffinity(term)),
		},
	}
}

func versionPods(term affinity.PodAffinityTerm) []affinity.Pod {
	return []affinity.Pod{
		{Name: "web-v2-a", Namespace: "default", Labels: labelMap("app", "web", "version", "v2"), Affinity: rolloutAffinity(term)},
		{Name: "web-v2-b", Namespace: "default", Labels: labelMap("app", "web", "version", "v2"), Affinity: rolloutAffinity(term)},
	}
}

func countPodsOnNode(cluster *affinity.Cluster, node, version string) int {
	count := 0
	for _, pod := range cluster.Pods {
		if pod.Node == node && pod.Labels["version"] == version {
			count++
		}
	}
	return count
}

// TestMatchLabelKeysRollingUpdateIsolation shows that matchLabelKeys:
// [version] scopes anti-affinity to the same ReplicaSet version: the two v1
// pods occupy both zones, but v2 pods are evaluated only against other v2
// pods (including the reverse check of v1 rules, whose augmented selector
// requires version=v1). The rollout places one v2 pod per zone and the final
// state passes the zero-violation audit.
func TestMatchLabelKeysRollingUpdateIsolation(t *testing.T) {
	term := rolloutTerm(true, false)
	cluster := rolloutCluster(term)
	sched := affinity.NewScheduler(cluster)

	first := versionPods(term)[0]
	assertEligible(t, sched, &first, "n1", true)
	assertEligible(t, sched, &first, "n2", true)

	plan, err := sched.PlaceAll(versionPods(term))
	if err != nil {
		t.Fatalf("rollout with matchLabelKeys must succeed: %v", err)
	}
	if len(plan.Placements) != 2 {
		t.Fatalf("expected 2 placements, got %d", len(plan.Placements))
	}
	byName := map[string]string{}
	for _, placement := range plan.Placements {
		byName[placement.PodName] = placement.Node
	}
	if byName["web-v2-a"] != "n1" || byName["web-v2-b"] != "n2" {
		t.Fatalf("v2 replicas must spread one per zone, got %v", byName)
	}
	if countPodsOnNode(cluster, "n1", "v2") != 1 || countPodsOnNode(cluster, "n2", "v2") != 1 {
		t.Fatalf("expected one v2 pod per node, cluster=%+v", cluster.Pods)
	}
	if violations := affinity.VerifyPlacement(cluster); len(violations) != 0 {
		t.Fatalf("rollout placement must be zero-violation: %+v", violations)
	}
}

// TestRolloutWithoutVersionKeysDeadlocks is the contrast control: a plain
// app=web anti-affinity rule makes every zone contain a matching v1 pod, so
// the first v2 pod has no feasible node and the rolling update stalls.
func TestRolloutWithoutVersionKeysDeadlocks(t *testing.T) {
	term := rolloutTerm(false, false)
	cluster := rolloutCluster(term)
	sched := affinity.NewScheduler(cluster)

	first := versionPods(term)[0]
	n1Result := assertEligible(t, sched, &first, "n1", false)
	if !hasRejection(n1Result, affinity.ReasonRequiredAntiAffinityConflict, "") {
		t.Fatalf("plain rule must block n1 via the v1 peer, got %+v", n1Result.Rejections)
	}
	if !hasRejection(n1Result, affinity.ReasonReverseAntiAffinityConflict, "default/web-v1-a") {
		t.Fatalf("plain reverse rule must also fire for web-v1-a, got %+v", n1Result.Rejections)
	}

	_, err := sched.PlaceAll(versionPods(term))
	var noFeasible *affinity.NoFeasibleNodeError
	if !errors.As(err, &noFeasible) {
		t.Fatalf("expected rollout deadlock as *NoFeasibleNodeError, got %T: %v", err, err)
	}
}

// TestMismatchLabelKeysVersionIsolation exercises mismatchLabelKeys on both
// sides of the symmetry check: a rule augmented with "version NotIn <owner>"
// only repels pods of a different version.
func TestMismatchLabelKeysVersionIsolation(t *testing.T) {
	term := rolloutTerm(false, true)
	cluster := &affinity.Cluster{
		Nodes: []affinity.Node{zoneNode("m1", "z1"), zoneNode("m2", "z2")},
		Pods: []affinity.Pod{
			activePod("legacy-v1", "default", "m1", labelMap("app", "web", "version", "v1"), rolloutAffinity(term)),
		},
	}
	sched := affinity.NewScheduler(cluster)

	// A v2 canary is a "different version" peer for the legacy owner's
	// mismatch rule, so m1 (same zone as legacy) is rejected via reverse.
	canaryV2 := &affinity.Pod{Name: "canary-v2", Namespace: "default", Labels: labelMap("app", "web", "version", "v2")}
	m1 := assertEligible(t, sched, canaryV2, "m1", false)
	if !hasRejection(m1, affinity.ReasonReverseAntiAffinityConflict, "default/legacy-v1") {
		t.Fatalf("mismatch keys must make legacy repel the v2 canary on m1: %+v", m1.Rejections)
	}
	assertEligible(t, sched, canaryV2, "m2", true)
	placement, err := sched.Schedule(canaryV2)
	if err != nil || placement.Node != "m2" {
		t.Fatalf("canary should land on m2, err=%v placement=%+v", err, placement)
	}

	// A same-version v1 pod does not match the NotIn [v1] augmentation and
	// may share the legacy zone.
	sameVersionV1 := &affinity.Pod{Name: "peer-v1", Namespace: "default", Labels: labelMap("app", "web", "version", "v1")}
	assertEligible(t, sched, sameVersionV1, "m1", true)
	placement, err = sched.Schedule(sameVersionV1)
	if err != nil || placement.Node != "m1" {
		t.Fatalf("same-version peer should be allowed on m1, err=%v placement=%+v", err, placement)
	}

	// Forward direction: the new pod's own mismatch rule counts only
	// different-version peers (legacy v1), blocking m1.
	forward := &affinity.Pod{
		Name: "new-v2", Namespace: "default", Labels: labelMap("app", "web", "version", "v2"),
		Affinity: rolloutAffinity(term),
	}
	forwardM1 := assertEligible(t, sched, forward, "m1", false)
	if !hasRejection(forwardM1, affinity.ReasonRequiredAntiAffinityConflict, "") {
		t.Fatalf("forward mismatch rule must count legacy v1 as a conflicting peer: %+v", forwardM1.Rejections)
	}
	assertEligible(t, sched, forward, "m2", true)
}

// TestEffectiveSelectorAugmentation checks the exported selector builder and
// guarantees the original term selector is not mutated.
func TestEffectiveSelectorAugmentation(t *testing.T) {
	base := affinity.NewLabelSelector(labelMap("app", "web"))
	term := affinity.PodAffinityTerm{
		LabelSelector:     base,
		MatchLabelKeys:    []string{"version"},
		MismatchLabelKeys: []string{"tenant"},
	}
	owner := &affinity.Pod{Labels: labelMap("version", "v7", "tenant", "team-a")}
	effective := affinity.EffectiveSelector(term, owner)
	if !affinity.MatchesSelector(effective, labelMap("app", "web", "version", "v7", "tenant", "team-b")) {
		t.Fatal("match key must require version=v7 while mismatch key requires tenant != team-a")
	}
	if affinity.MatchesSelector(effective, labelMap("app", "web", "version", "v7", "tenant", "team-a")) {
		t.Fatal("mismatch key must reject tenant=team-a")
	}
	if affinity.MatchesSelector(effective, labelMap("app", "web", "version", "v8", "tenant", "team-b")) {
		t.Fatal("different matched version must be rejected by the In augmentation")
	}
	if len(base.MatchExpressions) != 0 {
		t.Fatal("EffectiveSelector must not mutate the original selector")
	}
}
