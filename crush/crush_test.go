package crush

import (
	"errors"
	"math"
	"math/bits"
	"testing"
)

func add(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatal(err)
	}
}

func buildLinear(t *testing.T, weights ...float64) (*Cluster, int, []int) {
	t.Helper()
	c := NewCluster()
	_, err := c.AddRoot(1, "root")
	add(t, err)
	_, err = c.AddRack(1, 10, "rack")
	add(t, err)
	_, err = c.AddHost(10, 100, "host")
	add(t, err)
	ids := make([]int, 0, len(weights))
	for i, weight := range weights {
		id := 1000 + i
		_, err := c.AddOSD(100, id, "", weight)
		add(t, err)
		ids = append(ids, id)
	}
	return c, 1, ids
}

func TestTopologyWeightsAndOut(t *testing.T) {
	c := NewCluster()
	_, err := c.AddRoot(1, "root")
	add(t, err)
	_, err = c.AddRack(1, 10, "rack")
	add(t, err)
	_, err = c.AddHost(10, 100, "host-a")
	add(t, err)
	_, err = c.AddHost(10, 101, "host-b")
	add(t, err)
	_, err = c.AddOSD(100, 1000, "osd.0", 1)
	add(t, err)
	_, err = c.AddOSD(100, 1001, "osd.1", 2)
	add(t, err)
	_, err = c.AddOSD(101, 1002, "osd.2", 3)
	add(t, err)
	_, err = c.AddOSD(101, 1003, "osd.3", 0)
	add(t, err)

	root, _ := c.Node(1)
	rack, _ := c.Node(10)
	hostA, _ := c.Node(100)
	hostB, _ := c.Node(101)
	if got, want := root.Weight(), uint64(6*WeightScale); got != want {
		t.Fatalf("root weight = %d, want %d", got, want)
	}
	if rack.Weight() != root.Weight() || hostA.Weight() != uint64(3*WeightScale) || hostB.Weight() != uint64(3*WeightScale) {
		t.Fatalf("unexpected aggregate weights: rack=%d hosts=%d,%d",
			rack.Weight(), hostA.Weight(), hostB.Weight())
	}

	add(t, c.SetOut(1000, true))
	if root.Weight() != uint64(5*WeightScale) {
		t.Fatalf("root weight after out = %d, want %d", root.Weight(), 5*WeightScale)
	}
	add(t, c.SetWeight(1001, 4))
	if root.Weight() != uint64(7*WeightScale) {
		t.Fatalf("root weight after reweight = %d, want %d", root.Weight(), 7*WeightScale)
	}
	add(t, c.SetOut(1000, false))
	if root.Weight() != uint64(8*WeightScale) {
		t.Fatalf("root weight after in = %d, want %d", root.Weight(), 8*WeightScale)
	}

	add(t, c.SetOut(10, true))
	if root.Weight() != 0 {
		t.Fatalf("out rack weight = %d, want 0", root.Weight())
	}
	add(t, c.SetOut(10, false))
	if root.Weight() != uint64(8*WeightScale) {
		t.Fatalf("restored rack weight = %d, want %d", root.Weight(), 8*WeightScale)
	}

	if err := c.SetWeight(10, 2); !errors.Is(err, ErrBucketWeight) {
		t.Fatalf("bucket SetWeight error = %v, want ErrBucketWeight", err)
	}

	removed, err := c.Remove(1002)
	add(t, err)
	if len(removed) != 1 || removed[0] != 1002 {
		t.Fatalf("Remove returned %v", removed)
	}
	if root.Weight() != uint64(5*WeightScale) {
		t.Fatalf("root weight after remove = %d, want %d", root.Weight(), 5*WeightScale)
	}
}

func TestIntegerLogMatchesNaturalLog(t *testing.T) {
	for _, hash := range []uint32{1, 2, 3, 17, 65535, 1 << 20, 1<<31 - 1, 1 << 31, ^uint32(0)} {
		got := float64(negativeLogHash(hash)) / float64(logOne)
		want := -math.Log(float64(hash) / float64(uint64(1)<<32))
		if math.Abs(got-want) > 1e-8 {
			t.Fatalf("log(%d) = %.12f, want %.12f", hash, got, want)
		}
	}
	if negativeLogHash(3) <= negativeLogHash(4) {
		t.Fatal("negative log must increase as the hash decreases")
	}
}

func TestWeightDistribution(t *testing.T) {
	weights := []float64{1, 2, 3, 4}
	c, _, ids := buildLinear(t, weights...)
	const pgs = 60000
	counts := make(map[int]int)
	for pg := 0; pg < pgs; pg++ {
		got, err := c.PlaceWithDomain(pg, 1, FirstN, TypeOSD)
		if err != nil {
			t.Fatal(err)
		}
		if len(got) != 1 || got[0] == ItemNone {
			t.Fatalf("pg %d: bad placement %v", pg, got)
		}
		counts[got[0]]++
	}

	totalWeight := 10.0
	for i, id := range ids {
		want := weights[i] / totalWeight
		got := float64(counts[id]) / pgs
		if math.Abs(got-want) > 0.01 {
			t.Fatalf("osd %d share = %.4f, want %.4f (counts=%v)", id, got, want, counts)
		}
	}
}

func TestIndepWeightDistribution(t *testing.T) {
	weights := []float64{1, 2, 3, 4}
	c, _, ids := buildLinear(t, weights...)
	const pgs = 60000
	counts := make(map[int]int)
	for pg := 0; pg < pgs; pg++ {
		got, err := c.PlaceWithDomain(pg, 1, Indep, TypeOSD)
		if err != nil {
			t.Fatal(err)
		}
		if len(got) != 1 || got[0] == ItemNone {
			t.Fatalf("pg %d: bad placement %v", pg, got)
		}
		counts[got[0]]++
	}
	for i, id := range ids {
		want := weights[i] / 10
		got := float64(counts[id]) / pgs
		if math.Abs(got-want) > 0.01 {
			t.Fatalf("indep osd %d share = %.4f, want %.4f", id, got, want)
		}
	}
}

func TestReplicaDistributionByWeight(t *testing.T) {
	c := NewCluster()
	_, err := c.AddRoot(1, "root")
	add(t, err)
	_, err = c.AddRack(1, 10, "rack")
	add(t, err)
	weights := []float64{1, 2, 3, 4, 5, 6, 7, 8}
	ids := make([]int, len(weights))
	for i, weight := range weights {
		hostID := 100 + i
		ids[i] = 1000 + i
		_, err := c.AddHost(10, hostID, "")
		add(t, err)
		_, err = c.AddOSD(hostID, ids[i], "", weight)
		add(t, err)
	}

	const (
		pgs    = 50000
		copies = 3
	)
	counts := make(map[int]int)
	for pg := 0; pg < pgs; pg++ {
		got, err := c.PlaceFirstN(pg, copies)
		if err != nil {
			t.Fatal(err)
		}
		for _, id := range got {
			counts[id]++
		}
	}
	wantShares := ppsInclusion(weights, copies)
	for i, id := range ids {
		want := wantShares[i]
		got := float64(counts[id]) / pgs
		if math.Abs(got-want) > 0.05*want {
			t.Fatalf("osd %d replica share = %.4f, want %.4f", id, got, want)
		}
	}
}

func ppsInclusion(weights []float64, draws int) []float64 {
	states := make([]float64, 1<<len(weights))
	states[0] = 1
	for size := 0; size < draws; size++ {
		next := make([]float64, len(states))
		for mask, probability := range states {
			if probability == 0 || bits.OnesCount(uint(mask)) != size {
				continue
			}
			var remaining float64
			for i, weight := range weights {
				if mask&(1<<i) == 0 {
					remaining += weight
				}
			}
			for i, weight := range weights {
				if mask&(1<<i) == 0 {
					next[mask|1<<i] += probability * weight / remaining
				}
			}
		}
		states = next
	}
	inclusion := make([]float64, len(weights))
	for mask, probability := range states {
		if bits.OnesCount(uint(mask)) != draws {
			continue
		}
		for i := range weights {
			if mask&(1<<i) != 0 {
				inclusion[i] += probability
			}
		}
	}
	return inclusion
}

func buildGrid(t *testing.T, racks, hosts int, weight float64) (*Cluster, int, map[int]int, map[int]int) {
	t.Helper()
	c := NewCluster()
	_, err := c.AddRoot(1, "root")
	add(t, err)
	osdRack := make(map[int]int)
	osdHost := make(map[int]int)
	nextHost := 100
	nextOSD := 1000
	for r := 0; r < racks; r++ {
		rackID := 10 + r
		_, err := c.AddRack(1, rackID, "")
		add(t, err)
		for h := 0; h < hosts; h++ {
			hostID := nextHost
			nextHost++
			osdID := nextOSD
			nextOSD++
			_, err := c.AddHost(rackID, hostID, "")
			add(t, err)
			_, err = c.AddOSD(hostID, osdID, "", weight)
			add(t, err)
			osdRack[osdID] = rackID
			osdHost[osdID] = hostID
		}
	}
	return c, 1, osdRack, osdHost
}

func TestChooseLeafFailureDomainsAndBacktracking(t *testing.T) {
	// Exactly three racks, so filling three rack-distinct replicas forces the
	// third draw to backtrack away from already-used racks at the root.
	c, _, osdRack, osdHost := buildGrid(t, 3, 3, 1)
	for pg := 0; pg < 20000; pg++ {
		got, err := c.PlaceWithDomain(pg, 3, FirstN, TypeRack)
		if err != nil {
			t.Fatalf("pg %d: %v", pg, err)
		}
		if len(got) != 3 {
			t.Fatalf("pg %d: got %d items", pg, len(got))
		}
		seenRack := make(map[int]bool)
		for _, id := range got {
			if id == ItemNone {
				t.Fatalf("pg %d: found -1", pg)
			}
			rack := osdRack[id]
			if seenRack[rack] {
				t.Fatalf("pg %d: duplicate rack %d in %v", pg, rack, got)
			}
			seenRack[rack] = true
		}
	}

	for pg := 0; pg < 20000; pg++ {
		got, err := c.PlaceWithDomain(pg, 3, FirstN, TypeHost)
		if err != nil {
			t.Fatalf("pg %d: %v", pg, err)
		}
		seenHost := make(map[int]bool)
		for _, id := range got {
			host := osdHost[id]
			if seenHost[host] {
				t.Fatalf("pg %d: duplicate host %d in %v", pg, host, got)
			}
			seenHost[host] = true
		}
	}
}

func TestZeroWeightIsNeverSelected(t *testing.T) {
	weights := []float64{1, 0, 2, 3, 4}
	c, _, ids := buildLinear(t, weights...)
	zeroID := ids[1]
	counts := make(map[int]int)
	for pg := 0; pg < 30000; pg++ {
		got, err := c.PlaceWithDomain(pg, 3, FirstN, TypeOSD)
		if err != nil {
			t.Fatal(err)
		}
		for _, id := range got {
			if id == zeroID {
				t.Fatalf("zero-weight osd %d selected for pg %d", zeroID, pg)
			}
			counts[id]++
		}
	}
	if counts[zeroID] != 0 {
		t.Fatalf("zero-weight osd appeared %d times", counts[zeroID])
	}
	for pg := 0; pg < 10000; pg++ {
		got, err := c.PlaceWithDomain(pg, 3, Indep, TypeOSD)
		if err != nil {
			t.Fatal(err)
		}
		for _, id := range got {
			if id == zeroID {
				t.Fatalf("indep selected zero-weight osd %d for pg %d", zeroID, pg)
			}
		}
	}
}

func TestAllZeroTopologyFails(t *testing.T) {
	c, _, _ := buildLinear(t, 0, 0)
	got, err := c.PlaceWithDomain(1, 2, FirstN, TypeOSD)
	if !errors.Is(err, ErrInsufficient) {
		t.Fatalf("firstn error = %v, want ErrInsufficient", err)
	}
	if len(got) != 0 {
		t.Fatalf("firstn returned %v, want compact empty prefix", got)
	}

	got, err = c.PlaceWithDomain(1, 2, Indep, TypeOSD)
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 2 || got[0] != ItemNone || got[1] != ItemNone {
		t.Fatalf("indep returned %v, want [-1 -1]", got)
	}
}

func TestFirstNCompactVersusIndepFixedSlots(t *testing.T) {
	c, root, ids := buildLinear(t, 1)

	indep, err := c.PlaceRule(7, 0, ErasureRule(root, 2, TypeHost))
	if err != nil {
		t.Fatal(err)
	}
	if len(indep) != 2 || indep[0] != ids[0] || indep[1] != ItemNone {
		t.Fatalf("indep placement = %v, want [%d -1]", indep, ids[0])
	}

	firstn, err := c.PlaceRule(7, 0, ReplicatedRule(root, 2, TypeHost))
	if !errors.Is(err, ErrInsufficient) {
		t.Fatalf("firstn error = %v, want ErrInsufficient", err)
	}
	if len(firstn) != 1 || firstn[0] != ids[0] {
		t.Fatalf("firstn placement = %v, want compact [%d]", firstn, ids[0])
	}
}

func TestIndepDoesNotShiftOnOutage(t *testing.T) {
	c, _, _, _ := buildGrid(t, 2, 4, 1)
	const (
		pgs    = 4000
		shards = 4
	)
	before := make([][]int, pgs)
	for pg := 0; pg < pgs; pg++ {
		got, err := c.PlaceWithDomain(pg, shards, Indep, TypeHost)
		if err != nil {
			t.Fatal(err)
		}
		before[pg] = got
	}

	outOSD := before[0][1]
	add(t, c.SetOut(outOSD, true))

	for pg := 0; pg < pgs; pg++ {
		after, err := c.PlaceWithDomain(pg, shards, Indep, TypeHost)
		if err != nil {
			t.Fatal(err)
		}
		for shard := 0; shard < shards; shard++ {
			if before[pg][shard] == outOSD {
				continue
			}
			if after[shard] != before[pg][shard] {
				t.Fatalf("pg %d shard %d moved from %d to %d although osd %d was the only outage",
					pg, shard, before[pg][shard], after[shard], outOSD)
			}
		}
		if after[0] == ItemNone && before[pg][0] != outOSD {
			t.Fatalf("pg %d shard 0 unexpectedly failed", pg)
		}
		seenHosts := make(map[int]bool, shards)
		for _, id := range after {
			if id == ItemNone {
				continue
			}
			node, ok := c.Node(id)
			if !ok {
				t.Fatalf("pg %d references missing osd %d", pg, id)
			}
			hostID := node.Ancestor(TypeHost).ID
			if seenHosts[hostID] {
				t.Fatalf("pg %d has duplicate host %d in %v", pg, hostID, after)
			}
			seenHosts[hostID] = true
		}
	}
}

func TestIndepChooseDoesNotShiftOnOutage(t *testing.T) {
	c, root, ids := buildLinear(t, 1, 1, 1, 1)
	rule := NewRule(0, "indep-choose", 3,
		Take(root),
		ChooseIndep(0, TypeOSD),
		Emit(),
	)
	const pgs = 3000
	before := make([][]int, pgs)
	for pg := 0; pg < pgs; pg++ {
		got, err := c.PlaceRule(pg, 0, rule)
		if err != nil {
			t.Fatal(err)
		}
		before[pg] = got
	}
	outOSD := ids[0]
	add(t, c.SetOut(outOSD, true))
	for pg := 0; pg < pgs; pg++ {
		after, err := c.PlaceRule(pg, 0, rule)
		if err != nil {
			t.Fatal(err)
		}
		for i := range before[pg] {
			if before[pg][i] == outOSD {
				continue
			}
			if after[i] != before[pg][i] {
				t.Fatalf("pg %d choose shard %d moved from %d to %d",
					pg, i, before[pg][i], after[i])
			}
		}
	}
}

func TestIndepChooseKeepsFailedSlot(t *testing.T) {
	c, root, ids := buildLinear(t, 1, 1, 1, 1)
	rule := NewRule(0, "indep-choose-short", 5,
		Take(root),
		ChooseIndep(0, TypeOSD),
		Emit(),
	)
	got, err := c.PlaceRule(1, 0, rule)
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 5 || got[4] != ItemNone {
		t.Fatalf("placement = %v, want four items followed by -1", got)
	}
	seen := make(map[int]bool)
	for _, id := range got[:4] {
		if id == ItemNone || seen[id] {
			t.Fatalf("bad indep prefix %v (all osds %v)", got, ids)
		}
		seen[id] = true
	}
}

func TestIndepZeroWeightDoesNotShiftOtherShards(t *testing.T) {
	c, _, _, _ := buildGrid(t, 2, 4, 1)
	const (
		pgs    = 3000
		shards = 4
	)
	before := make([][]int, pgs)
	for pg := 0; pg < pgs; pg++ {
		got, err := c.PlaceWithDomain(pg, shards, Indep, TypeHost)
		if err != nil {
			t.Fatal(err)
		}
		before[pg] = got
	}
	zeroed := before[5][2]
	add(t, c.SetOSDWeight(zeroed, 0))
	for pg := 0; pg < pgs; pg++ {
		after, err := c.PlaceWithDomain(pg, shards, Indep, TypeHost)
		if err != nil {
			t.Fatal(err)
		}
		for shard := 0; shard < shards; shard++ {
			if before[pg][shard] == zeroed {
				continue
			}
			if after[shard] != before[pg][shard] {
				t.Fatalf("pg %d shard %d moved after zeroing osd %d: %d -> %d",
					pg, shard, zeroed, before[pg][shard], after[shard])
			}
			if after[shard] == zeroed {
				t.Fatalf("pg %d shard %d selected zero-weight osd %d", pg, shard, zeroed)
			}
		}
	}
}

func TestChooseVM(t *testing.T) {
	c, root, _, _ := buildGrid(t, 2, 2, 1)
	rule := NewRule(0, "choose-hosts", 2,
		Take(root),
		Choose(2, TypeHost),
		Emit(),
	)
	got, err := c.PlaceRule(19, 0, rule)
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 2 || got[0] == got[1] {
		t.Fatalf("choose returned %v", got)
	}
	for _, id := range got {
		node, ok := c.Node(id)
		if !ok || node.Type != TypeHost {
			t.Fatalf("item %d is not a host", id)
		}
	}
}

func TestUnaffectedFirstNPGsRemainStable(t *testing.T) {
	c, _, _, _ := buildGrid(t, 2, 4, 1)
	const (
		pgs    = 4000
		copies = 3
	)
	before := make([][]int, pgs)
	for pg := 0; pg < pgs; pg++ {
		got, err := c.PlaceWithDomain(pg, copies, FirstN, TypeHost)
		if err != nil {
			t.Fatal(err)
		}
		before[pg] = got
	}
	outOSD := before[3][2]
	add(t, c.SetOut(outOSD, true))

	moved := 0
	for pg := 0; pg < pgs; pg++ {
		after, err := c.PlaceWithDomain(pg, copies, FirstN, TypeHost)
		if err != nil {
			t.Fatal(err)
		}
		affected := false
		for _, id := range before[pg] {
			if id == outOSD {
				affected = true
			}
		}
		if !affected {
			for i := range before[pg] {
				if before[pg][i] != after[i] {
					t.Fatalf("pg %d moved unaffected placement %v -> %v", pg, before[pg], after)
				}
			}
			continue
		}
		moved++
	}
	if moved == 0 {
		t.Fatal("expected at least one affected PG")
	}
}

func TestDeterministicAcrossInsertionOrder(t *testing.T) {
	build := func(order []int) *Cluster {
		c := NewCluster()
		_, err := c.AddRoot(1, "root")
		add(t, err)
		_, err = c.AddRack(1, 10, "rack")
		add(t, err)
		for _, host := range order {
			_, err := c.AddHost(10, host, "")
			add(t, err)
			_, err = c.AddOSD(host, 1000+host, "", 1)
			add(t, err)
		}
		return c
	}
	a := build([]int{100, 101, 102, 103})
	b := build([]int{103, 101, 100, 102})
	for pg := 0; pg < 2000; pg++ {
		gotA, err := a.PlaceWithDomain(pg, 2, FirstN, TypeHost)
		if err != nil {
			t.Fatal(err)
		}
		gotB, err := b.PlaceWithDomain(pg, 2, FirstN, TypeHost)
		if err != nil {
			t.Fatal(err)
		}
		for i := range gotA {
			if gotA[i] != gotB[i] {
				t.Fatalf("pg %d differs by insertion order: %v vs %v", pg, gotA, gotB)
			}
		}
	}
}
