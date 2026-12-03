package skewjoin_test

import (
	"context"
	"math"
	"math/rand"
	"reflect"
	"sort"
	"strconv"
	"strings"
	"testing"

	"prescreen.local/ps-d2b91acd2b/skewjoin"
)

// UserKey is the join key. Null=true models the SQL NULL placeholder bucket
// (a comparable struct so the package stays generic over K).
type UserKey struct {
	ID   int64
	Null bool
}

func (k UserKey) String() string {
	if k.Null {
		return "NULL"
	}
	return "user:" + itoa(k.ID)
}

func itoa(v int64) string {
	if v == 0 {
		return "0"
	}
	neg := v < 0
	if neg {
		v = -v
	}
	var buf [24]byte
	i := len(buf)
	for v > 0 {
		i--
		buf[i] = byte('0' + v%10)
		v /= 10
	}
	if neg {
		i--
		buf[i] = '-'
	}
	return string(buf[i:])
}

type Order struct {
	User   int64
	Amount int64
	Region string
}

type Account struct {
	ID   int64
	Name string
	Tier int
}

func testEnv() *skewjoin.Env[UserKey, Order, Account] {
	return &skewjoin.Env[UserKey, Order, Account]{
		Hash:       skewjoin.DefaultHash[UserKey],
		KeyBytes:   func(UserKey) int { return 16 },
		LeftBytes:  func(o Order) int { return 16 + len(o.Region) },
		RightBytes: func(a Account) int { return 16 + len(a.Name) },
	}
}

func regionFor(rng *rand.Rand) string {
	regions := []string{"cn-east", "cn-north", "cn-south", "us-west", "eu-cent"}
	return regions[rng.Intn(len(regions))]
}

// genExtreme90 builds the flagship workload: key user:0 holds exactly 90% of
// 48,000 left rows; 64 normal keys share the tail. The hot right key has only
// 2 account rows (dimension table) while normal keys have 3 each.
func genExtreme90() (left []skewjoin.Row[UserKey, Order], right []skewjoin.Row[UserKey, Account], hot UserKey) {
	hot = UserKey{ID: 0}
	rng := rand.New(rand.NewSource(101))
	var lid, rid int64

	for i := 0; i < 43200; i++ {
		lid++
		left = append(left, skewjoin.Row[UserKey, Order]{
			ID: lid, Key: hot,
			Value: Order{User: 0, Amount: rng.Int63n(10000), Region: regionFor(rng)},
		})
	}
	for keyID := int64(1); keyID <= 64; keyID++ {
		for i := 0; i < 75; i++ {
			lid++
			left = append(left, skewjoin.Row[UserKey, Order]{
				ID: lid, Key: UserKey{ID: keyID},
				Value: Order{User: keyID, Amount: rng.Int63n(10000), Region: regionFor(rng)},
			})
		}
	}

	for i := 0; i < 2; i++ {
		rid++
		right = append(right, skewjoin.Row[UserKey, Account]{
			ID: rid, Key: hot, Value: Account{ID: 0, Name: "system-account", Tier: 9},
		})
	}
	for keyID := int64(1); keyID <= 64; keyID++ {
		for i := 0; i < 3; i++ {
			rid++
			right = append(right, skewjoin.Row[UserKey, Account]{
				ID: rid, Key: UserKey{ID: keyID},
				Value: Account{ID: keyID, Name: "acct-" + itoa(keyID) + "-" + itoa(int64(i)), Tier: 1 + i},
			})
		}
	}
	return left, right, hot
}

// genMultiKey builds a mixed skew workload with three keys above 30% on the
// left, including the NULL-placeholder key, plus a long uniform tail and a
// right-only key with no left matches.
func genMultiKey() (left []skewjoin.Row[UserKey, Order], right []skewjoin.Row[UserKey, Account], heavies []UserKey) {
	h0 := UserKey{ID: 100}
	h1 := UserKey{ID: 200}
	h2 := UserKey{Null: true}
	heavies = []UserKey{h0, h1, h2}
	rng := rand.New(rand.NewSource(202))
	var lid, rid int64

	addLeft := func(key UserKey, n int) {
		for i := 0; i < n; i++ {
			lid++
			left = append(left, skewjoin.Row[UserKey, Order]{
				ID: lid, Key: key,
				Value: Order{User: key.ID, Amount: rng.Int63n(100000), Region: regionFor(rng)},
			})
		}
	}
	addLeft(h0, 14001) // 35.0025%
	addLeft(h1, 12803) // 32.0075%
	addLeft(h2, 12400) // 31.0000%

	// 796 tail rows round-robined over keys 1..20.
	for i := 0; i < 796; i++ {
		keyID := int64(1 + i%20)
		lid++
		left = append(left, skewjoin.Row[UserKey, Order]{
			ID: lid, Key: UserKey{ID: keyID},
			Value: Order{User: keyID, Amount: rng.Int63n(100000), Region: regionFor(rng)},
		})
	}

	addRight := func(key UserKey, n int, name string) {
		for i := 0; i < n; i++ {
			rid++
			right = append(right, skewjoin.Row[UserKey, Account]{
				ID: rid, Key: key,
				Value: Account{ID: key.ID, Name: name + "-" + itoa(int64(i)), Tier: i + 1},
			})
		}
	}
	addRight(h0, 5, "hot100")
	addRight(h1, 8, "hot200")
	addRight(h2, 3, "null-placeholder")
	for keyID := int64(1); keyID <= 20; keyID++ {
		addRight(UserKey{ID: keyID}, 2, "tail")
	}
	addRight(UserKey{ID: 999}, 10, "right-only")
	return left, right, heavies
}

func newTestPlanner(t *testing.T, workers int, cfgMod func(*skewjoin.Config[UserKey, Order, Account])) *skewjoin.Planner[UserKey, Order, Account] {
	t.Helper()
	cfg := skewjoin.Config[UserKey, Order, Account]{
		Workers:   workers,
		Env:       testEnv(),
		Threshold: 0.30,
		Sample:    skewjoin.SampleOptions{Ratio: 0.1, Seed: 7},
	}
	if cfgMod != nil {
		cfgMod(&cfg)
	}
	planner, err := skewjoin.NewPlanner(cfg)
	if err != nil {
		t.Fatalf("NewPlanner: %v", err)
	}
	return planner
}

func keySet(keys []UserKey) map[UserKey]struct{} {
	m := make(map[UserKey]struct{}, len(keys))
	for _, k := range keys {
		m[k] = struct{}{}
	}
	return m
}

func findKeyRoute(dist *skewjoin.Distribution[UserKey, Order, Account], key UserKey) *skewjoin.KeyRoute[UserKey] {
	for i := range dist.KeyRoutes {
		if dist.KeyRoutes[i].Key == key {
			return &dist.KeyRoutes[i]
		}
	}
	return nil
}

func sameIntSet(a, b []int) bool {
	if len(a) != len(b) {
		return false
	}
	seen := make(map[int]int, len(a))
	for _, x := range a {
		seen[x]++
	}
	for _, x := range b {
		seen[x]--
		if seen[x] < 0 {
			return false
		}
	}
	return true
}

// assertRoutingInvariants verifies the no-duplicate/no-omission contract and
// the visibility rule for every strategy distribution.
func assertRoutingInvariants(
	t *testing.T,
	dist *skewjoin.Distribution[UserKey, Order, Account],
	left []skewjoin.Row[UserKey, Order],
	right []skewjoin.Row[UserKey, Account],
	heavy map[UserKey]struct{},
	env *skewjoin.Env[UserKey, Order, Account],
	workers int,
) {
	t.Helper()
	if len(dist.Workers) != workers {
		t.Fatalf("workers: got %d bundles want %d", len(dist.Workers), workers)
	}

	// Left side: every input row appears exactly once, at the mandated worker.
	leftOcc := make(map[int64]int)
	leftOwner := make(map[int64]int)
	bundleLeftCount := make([]int, workers)
	for wi, bundle := range dist.Workers {
		for _, row := range bundle.Left {
			leftOcc[row.ID]++
			bundleLeftCount[wi]++
			if owner, dup := leftOwner[row.ID]; dup {
				t.Fatalf("left row %d delivered to workers %d and %d", row.ID, owner, wi)
			}
			leftOwner[row.ID] = wi
		}
	}
	if len(leftOwner) != len(left) {
		t.Fatalf("left coverage: %d unique rows routed, %d input", len(leftOwner), len(left))
	}
	for _, row := range left {
		if leftOcc[row.ID] != 1 {
			t.Fatalf("left row %d occurrence count %d (want 1)", row.ID, leftOcc[row.ID])
		}
		owner := leftOwner[row.ID]
		if owner < 0 || owner >= workers {
			t.Fatalf("left row %d bad owner %d", row.ID, owner)
		}
		_, isHeavy := heavy[row.Key]
		if dist.Strategy == skewjoin.StrategySplitBroadcast && isHeavy {
			// Round-robin ownership is checked per-key via KeyRoutes counts.
			continue
		}
		want := int(env.HashKey(row.Key) % uint64(workers))
		if owner != want {
			t.Fatalf("left row %d key %s owner=%d hashWorker=%d strategy=%s",
				row.ID, row.Key, owner, want, dist.Strategy)
		}
	}

	// Right side: multiplicity and placement rules per strategy.
	rightOcc := make(map[int64]int)
	rightOwners := make(map[int64][]int)
	bundleRightCount := make([]int, workers)
	for wi, bundle := range dist.Workers {
		for _, row := range bundle.Right {
			rightOcc[row.ID]++
			bundleRightCount[wi]++
			rightOwners[row.ID] = append(rightOwners[row.ID], wi)
		}
	}
	for _, row := range right {
		occ := rightOcc[row.ID]
		if occ == 0 {
			t.Fatalf("right row %d (key %s) missing from distribution", row.ID, row.Key)
		}
		owners := rightOwners[row.ID]
		_, isHeavy := heavy[row.Key]
		switch {
		case dist.Strategy == skewjoin.StrategyFullBroadcast:
			if occ != workers {
				t.Fatalf("full-broadcast right row %d copies=%d want %d", row.ID, occ, workers)
			}
			all := make([]int, workers)
			for i := range all {
				all[i] = i
			}
			if !sameIntSet(owners, all) {
				t.Fatalf("full-broadcast right row %d owners=%v", row.ID, owners)
			}
		case dist.Strategy == skewjoin.StrategySplitBroadcast && isHeavy:
			kr := findKeyRoute(dist, row.Key)
			if kr == nil {
				t.Fatalf("no KeyRoute for heavy key %s", row.Key)
			}
			if occ != len(kr.Holders) {
				t.Fatalf("heavy right row %d copies=%d holders=%d", row.ID, occ, len(kr.Holders))
			}
			if !sameIntSet(owners, kr.Holders) {
				t.Fatalf("heavy right row %d owners=%v holders=%v", row.ID, owners, kr.Holders)
			}
		default:
			if occ != 1 {
				t.Fatalf("hash right row %d copies=%d want 1", row.ID, occ)
			}
			want := int(env.HashKey(row.Key) % uint64(workers))
			if owners[0] != want {
				t.Fatalf("right row %d key %s owner=%d hashWorker=%d", row.ID, row.Key, owners[0], want)
			}
		}
	}

	// Visibility rule: for every worker holding at least one left row of key
	// k, its right bundle must contain the COMPLETE right set of k exactly
	// once (and no foreign-key rows are relevant to the join).
	rightIDsByKey := make(map[UserKey]map[int64]struct{})
	for _, row := range right {
		set := rightIDsByKey[row.Key]
		if set == nil {
			set = make(map[int64]struct{})
			rightIDsByKey[row.Key] = set
		}
		set[row.ID] = struct{}{}
	}
	for wi, bundle := range dist.Workers {
		held := make(map[UserKey]struct{})
		for _, row := range bundle.Left {
			held[row.Key] = struct{}{}
		}
		for key := range held {
			seen := make(map[int64]int)
			for _, row := range bundle.Right {
				if row.Key == key {
					seen[row.ID]++
				}
			}
			wantSet := rightIDsByKey[key]
			if len(seen) != len(wantSet) {
				t.Fatalf("worker %d key %s: right rows visible=%d want=%d", wi, key, len(seen), len(wantSet))
			}
			for id, count := range seen {
				if _, ok := wantSet[id]; !ok {
					t.Fatalf("worker %d key %s: unexpected right row %d", wi, key, id)
				}
				if count != 1 {
					t.Fatalf("worker %d key %s: right row %d seen %d times (want exactly 1)", wi, key, id, count)
				}
			}
			for id := range wantSet {
				if seen[id] != 1 {
					t.Fatalf("worker %d key %s: missing right row %d", wi, key, id)
				}
			}
		}
	}

	// Ledger must reconcile with the cost model and per-worker counters.
	var ledgerBytes int64
	ledgerDeliveries := make([]int, workers)
	ledgerBytesByWorker := make([]int64, workers)
	for _, d := range dist.Deliveries {
		if d.ToWorker < 0 || d.ToWorker >= workers {
			t.Fatalf("delivery to invalid worker %d", d.ToWorker)
		}
		if d.Bytes <= 0 {
			t.Fatalf("delivery with non-positive bytes: %+v", d)
		}
		ledgerBytes += d.Bytes
		ledgerDeliveries[d.ToWorker]++
		ledgerBytesByWorker[d.ToWorker] += d.Bytes
	}
	if ledgerBytes != dist.Cost.NetworkBytes {
		t.Fatalf("ledger bytes %d != cost NetworkBytes %d", ledgerBytes, dist.Cost.NetworkBytes)
	}
	for wi := range workers {
		wc := dist.Cost.WorkerCosts[wi]
		if ledgerBytesByWorker[wi] != wc.NetworkBytes {
			t.Fatalf("worker %d ledger bytes %d cost %d", wi, ledgerBytesByWorker[wi], wc.NetworkBytes)
		}
		if ledgerDeliveries[wi] != bundleLeftCount[wi]+bundleRightCount[wi] {
			t.Fatalf("worker %d delivery count %d != bundle rows %d",
				wi, ledgerDeliveries[wi], bundleLeftCount[wi]+bundleRightCount[wi])
		}
	}

	// Heavy-key round-robin load vectors differ by at most one row.
	if dist.Strategy == skewjoin.StrategySplitBroadcast {
		for _, kr := range dist.KeyRoutes {
			if !kr.Heavy {
				continue
			}
			var mn, mx int64 = math.MaxInt64, 0
			for _, c := range kr.LeftCountsByWorker {
				if c < mn {
					mn = c
				}
				if c > mx {
					mx = c
				}
			}
			if mx-mn > 1 {
				t.Fatalf("heavy key %s round-robin counts %v unbalanced (min %d max %d)",
					kr.Key, kr.LeftCountsByWorker, mn, mx)
			}
		}
	}
}

func runAndCompare(
	t *testing.T,
	planner *skewjoin.Planner[UserKey, Order, Account],
	env *skewjoin.Env[UserKey, Order, Account],
	left []skewjoin.Row[UserKey, Order],
	right []skewjoin.Row[UserKey, Account],
	strategy skewjoin.StrategyKind,
	heavy map[UserKey]struct{},
	workers int,
) *skewjoin.Result[UserKey, Order, Account] {
	t.Helper()
	dist, err := planner.Route(left, right, strategy)
	if err != nil {
		t.Fatalf("Route(%s): %v", strategy, err)
	}
	assertRoutingInvariants(t, dist, left, right, heavy, env, workers)

	cluster := skewjoin.NewCluster(env)
	result, err := cluster.Execute(context.Background(), dist)
	if err != nil {
		t.Fatalf("Execute(%s): %v", strategy, err)
	}
	reference := skewjoin.ReferenceJoin(left, right)
	if !skewjoin.PairMultisetEqual(result.Matches, reference) {
		t.Fatalf("strategy %s: result mismatch vs single-machine reference: got %d matches, want %d",
			strategy, len(result.Matches), len(reference))
	}
	if want := skewjoin.CountMatches(left, right); int64(len(result.Matches)) != want {
		t.Fatalf("strategy %s: match count %d != formula %d", strategy, len(result.Matches), want)
	}
	return result
}

// TestExtremeSingleKey90 is the headline 90% skew conformance + balance test.
func TestExtremeSingleKey90(t *testing.T) {
	const workers = 8
	env := testEnv()
	left, right, hot := genExtreme90()
	planner := newTestPlanner(t, workers, nil)

	plan, err := planner.Plan(left, right)
	if err != nil {
		t.Fatalf("Plan: %v", err)
	}

	if len(plan.Analysis.Heavy) != 1 || plan.Analysis.Heavy[0].Key != hot {
		keys := make([]UserKey, 0, len(plan.Analysis.Heavy))
		for _, h := range plan.Analysis.Heavy {
			keys = append(keys, h.Key)
		}
		t.Fatalf("HeavyKeys = %v, want exactly [%s]", keys, hot)
	}
	if len(plan.HeavyKeys) != 1 || plan.HeavyKeys[0] != hot {
		t.Fatalf("plan.HeavyKeys = %v want [%s]", plan.HeavyKeys, hot)
	}
	if plan.Strategy != skewjoin.StrategySplitBroadcast {
		t.Fatalf("selected strategy = %s (%s); costs: %s", plan.Strategy, plan.Reason, costDump(plan.Costs))
	}

	heavy := keySet([]UserKey{hot})
	result := runAndCompare(t, planner, env, left, right, plan.Strategy, heavy, workers)

	wantMatches := int64(43200*2 + 64*75*3)
	if int64(len(result.Matches)) != wantMatches {
		t.Fatalf("matches = %d want %d", len(result.Matches), wantMatches)
	}

	// Per-key round-robin placed exactly 5400 hot left rows on every worker.
	kr := findKeyRoute(plan.Distribution, hot)
	if kr == nil {
		t.Fatal("missing hot KeyRoute")
	}
	wantHotPerWorker := int64(43200 / workers)
	for wi, count := range kr.LeftCountsByWorker {
		if count != wantHotPerWorker {
			t.Fatalf("worker %d hot left count = %d want %d", wi, count, wantHotPerWorker)
		}
	}
	if len(kr.Holders) != workers {
		t.Fatalf("hot holders = %v want all %d workers", kr.Holders, workers)
	}

	// Load balance: split plan max worker rows is far below full hash hotspot,
	// and the measured cluster imbalance is tiny.
	fullHash := plan.Costs[skewjoin.StrategyFullHash]
	split := plan.Costs[skewjoin.StrategySplitBroadcast]
	if split.MaxWorkerRows*4 >= fullHash.MaxWorkerRows {
		t.Fatalf("balance not improved: split max rows %d, full-hash max rows %d",
			split.MaxWorkerRows, fullHash.MaxWorkerRows)
	}
	if fullHash.MaxRowImbalance < 3 {
		t.Fatalf("full-hash imbalance %.2f unexpectedly small", fullHash.MaxRowImbalance)
	}
	if result.Stats.MaxRowImbalance > 0.1 {
		t.Fatalf("executed cluster row imbalance %.3f too high", result.Stats.MaxRowImbalance)
	}
	t.Logf("extreme90: matches=%d fullHashMaxRows=%d splitMaxRows=%d clusterImbalance=%.4f splitNet=%d fullNet=%d",
		len(result.Matches), fullHash.MaxWorkerRows, split.MaxWorkerRows,
		result.Stats.MaxRowImbalance, split.NetworkBytes, fullHash.NetworkBytes)

	// Precise network delta: the two hot right rows are broadcast to 8
	// workers instead of shipped once, adding exactly 14 row copies.
	hotRightBytes := env.RightRowBytes(right[0])
	if delta := split.NetworkBytes - fullHash.NetworkBytes; delta != 14*hotRightBytes {
		t.Fatalf("split-vs-hash network delta = %d want %d (14 extra hot copies)", delta, 14*hotRightBytes)
	}

	// The full-broadcast model charges every right row to every worker.
	var rightBytesTotal int64
	for _, row := range right {
		rightBytesTotal += env.RightRowBytes(row)
	}
	fullBC := plan.Costs[skewjoin.StrategyFullBroadcast]
	var leftBytesTotal int64
	for _, row := range left {
		leftBytesTotal += env.LeftRowBytes(row)
	}
	if want := leftBytesTotal + rightBytesTotal*workers; fullBC.NetworkBytes != want {
		t.Fatalf("full-broadcast network = %d want %d", fullBC.NetworkBytes, want)
	}

	// Every candidate strategy must route and execute to the same zero-error
	// result, and its freshly computed cost must equal the planner's model.
	for _, strategy := range skewjoin.AllStrategies {
		dist, err := planner.Route(left, right, strategy)
		if err != nil {
			t.Fatalf("Route(%s): %v", strategy, err)
		}
		if !reflect.DeepEqual(dist.Cost, plan.Costs[strategy]) {
			t.Fatalf("cost model mismatch for %s:\nroute=%+v\nplan=%+v", strategy, dist.Cost, plan.Costs[strategy])
		}
		runAndCompare(t, planner, env, left, right, strategy, heavy, workers)
	}

	// Operator plan must expose the split/broadcast operators and key routes.
	op := plan.OperatorPlan()
	kinds := map[string]bool{}
	for _, o := range op.Operators {
		kinds[o.Kind] = true
	}
	for _, wantKind := range []string{"RoundRobinSplit", "Broadcast", "HashShuffle", "LocalHashJoin"} {
		if !kinds[wantKind] {
			t.Fatalf("operator plan missing %s; operators=%v", wantKind, op.Operators)
		}
	}
}

// TestMultiKeyMixedSkew covers three concurrent heavy keys (including NULL
// placeholder), mixed with a tail and a right-only key.
func TestMultiKeyMixedSkew(t *testing.T) {
	const workers = 8
	env := testEnv()
	left, right, heavies := genMultiKey()
	planner := newTestPlanner(t, workers, func(cfg *skewjoin.Config[UserKey, Order, Account]) {
		cfg.Sample.Seed = 202
	})

	plan, err := planner.Plan(left, right)
	if err != nil {
		t.Fatalf("Plan: %v", err)
	}
	got := map[UserKey]bool{}
	for _, h := range plan.Analysis.Heavy {
		got[h.Key] = true
	}
	if len(got) != len(heavies) {
		t.Fatalf("HeavyKeys = %v want %v", heavyKeyList(plan.Analysis.Heavy), heavies)
	}
	for _, k := range heavies {
		if !got[k] {
			t.Fatalf("planted heavy key %s not detected; got %v", k, heavyKeyList(plan.Analysis.Heavy))
		}
	}
	if plan.Strategy != skewjoin.StrategySplitBroadcast {
		t.Fatalf("strategy = %s want split_and_broadcast (%s)", plan.Strategy, costDump(plan.Costs))
	}

	heavy := keySet(heavies)
	result := runAndCompare(t, planner, env, left, right, plan.Strategy, heavy, workers)
	if want := skewjoin.CountMatches(left, right); int64(len(result.Matches)) != want {
		t.Fatalf("matches = %d want %d", len(result.Matches), want)
	}

	split := plan.Costs[skewjoin.StrategySplitBroadcast]
	if split.BroadcastCopies != (5+8+3)*workers {
		t.Fatalf("broadcast copies = %d want %d", split.BroadcastCopies, (5+8+3)*workers)
	}

	// NULL placeholder key is balanced like any other heavy key.
	nullRoute := findKeyRoute(plan.Distribution, UserKey{Null: true})
	if nullRoute == nil {
		t.Fatal("missing NULL key route")
	}
	var mn, mx int64 = math.MaxInt64, 0
	for _, c := range nullRoute.LeftCountsByWorker {
		mn = min64(mn, c)
		mx = max64(mx, c)
	}
	if mx-mn > 1 {
		t.Fatalf("NULL key counts unbalanced: %v", nullRoute.LeftCountsByWorker)
	}

	for _, strategy := range skewjoin.AllStrategies {
		runAndCompare(t, planner, env, left, right, strategy, heavy, workers)
	}
	t.Logf("multi-key: matches=%d splitMaxRows=%d fullHashMaxRows=%d imbalance=%.4f",
		len(result.Matches), split.MaxWorkerRows, plan.Costs[skewjoin.StrategyFullHash].MaxWorkerRows,
		result.Stats.MaxRowImbalance)
}

// TestEmptyMatchSets covers empty right table, fully disjoint keys and a
// skewed key with no right match alongside matching tail keys.
func TestEmptyMatchSets(t *testing.T) {
	const workers = 8
	env := testEnv()

	buildSkewedLeft := func(normalKeys int, perKey int) []skewjoin.Row[UserKey, Order] {
		var rows []skewjoin.Row[UserKey, Order]
		var id int64
		for i := 0; i < 18000; i++ {
			id++
			rows = append(rows, skewjoin.Row[UserKey, Order]{ID: id, Key: UserKey{ID: 0}, Value: Order{Region: "cn-east"}})
		}
		for k := int64(1); k <= int64(normalKeys); k++ {
			for i := 0; i < perKey; i++ {
				id++
				rows = append(rows, skewjoin.Row[UserKey, Order]{ID: id, Key: UserKey{ID: k}, Value: Order{Region: "cn-north"}})
			}
		}
		return rows
	}

	t.Run("empty right table", func(t *testing.T) {
		left := buildSkewedLeft(100, 20)
		planner := newTestPlanner(t, workers, nil)
		plan, err := planner.Plan(left, nil)
		if err != nil {
			t.Fatal(err)
		}
		if plan.Strategy != skewjoin.StrategySplitBroadcast {
			t.Fatalf("strategy=%s want split; costs=%s", plan.Strategy, costDump(plan.Costs))
		}
		result := runAndCompare(t, planner, env, left, nil, plan.Strategy, keySet([]UserKey{{ID: 0}}), workers)
		if len(result.Matches) != 0 {
			t.Fatalf("expected 0 matches, got %d", len(result.Matches))
		}
	})

	t.Run("fully disjoint keys", func(t *testing.T) {
		left := buildSkewedLeft(100, 20)
		var right []skewjoin.Row[UserKey, Account]
		for i := int64(0); i < 30; i++ {
			right = append(right, skewjoin.Row[UserKey, Account]{
				ID: i + 1, Key: UserKey{ID: 1000 + i}, Value: Account{Name: "disjoint"},
			})
		}
		planner := newTestPlanner(t, workers, nil)
		plan, err := planner.Plan(left, right)
		if err != nil {
			t.Fatal(err)
		}
		result := runAndCompare(t, planner, env, left, right, plan.Strategy, keySet([]UserKey{{ID: 0}}), workers)
		if len(result.Matches) != 0 {
			t.Fatalf("expected 0 matches, got %d", len(result.Matches))
		}
		for _, strategy := range skewjoin.AllStrategies {
			runAndCompare(t, planner, env, left, right, strategy, keySet([]UserKey{{ID: 0}}), workers)
		}
	})

	t.Run("hot key unmatched but tail matches", func(t *testing.T) {
		left := buildSkewedLeft(100, 20) // tail keys 1..100, 20 rows each
		var right []skewjoin.Row[UserKey, Account]
		var rid int64
		for k := int64(1); k <= 50; k++ { // only keys 1..50 have right rows
			for i := 0; i < 2; i++ {
				rid++
				right = append(right, skewjoin.Row[UserKey, Account]{
					ID: rid, Key: UserKey{ID: k}, Value: Account{Name: "tail-acct"},
				})
			}
		}
		planner := newTestPlanner(t, workers, nil)
		plan, err := planner.Plan(left, right)
		if err != nil {
			t.Fatal(err)
		}
		heavy := keySet([]UserKey{{ID: 0}})
		result := runAndCompare(t, planner, env, left, right, plan.Strategy, heavy, workers)
		want := int64(50 * 20 * 2)
		if int64(len(result.Matches)) != want {
			t.Fatalf("matches=%d want %d", len(result.Matches), want)
		}
		// The unmatched hot left rows must still be balanced across workers.
		kr := findKeyRoute(plan.Distribution, UserKey{ID: 0})
		if kr == nil {
			t.Fatal("missing hot route")
		}
		var mn, mx int64 = math.MaxInt64, 0
		for _, c := range kr.LeftCountsByWorker {
			mn = min64(mn, c)
			mx = max64(mx, c)
		}
		if mx-mn > 1 {
			t.Fatalf("unmatched hot key counts unbalanced: %v", kr.LeftCountsByWorker)
		}
	})

	t.Run("both tables empty", func(t *testing.T) {
		planner := newTestPlanner(t, workers, nil)
		plan, err := planner.Plan(nil, nil)
		if err != nil {
			t.Fatal(err)
		}
		if len(plan.Analysis.Heavy) != 0 || plan.Strategy != skewjoin.StrategyFullHash {
			t.Fatalf("empty plan heavy=%v strategy=%s", plan.Analysis.Heavy, plan.Strategy)
		}
		result := runAndCompare(t, planner, env, nil, nil, plan.Strategy, map[UserKey]struct{}{}, workers)
		if len(result.Matches) != 0 {
			t.Fatalf("empty input produced %d matches", len(result.Matches))
		}
	})
}

// TestDetectorPathsAndBoundary validates sampling determinism, agreement of the
// three detection paths and the strict 30% boundary.
func TestDetectorPathsAndBoundary(t *testing.T) {
	left, _, hot := genExtreme90()
	env := testEnv()

	first := skewjoin.DetectHeavyKeysTwoPhase(left, 0.30, skewjoin.SampleOptions{Ratio: 0.1, Seed: 7})
	second := skewjoin.DetectHeavyKeysTwoPhase(left, 0.30, skewjoin.SampleOptions{Ratio: 0.1, Seed: 7})
	if !reflect.DeepEqual(first, second) {
		t.Fatal("two-phase detector not deterministic for fixed seed")
	}
	if len(first.Heavy) != 1 || first.Heavy[0].Key != hot {
		t.Fatalf("two-phase heavy = %v want [%s]", heavyKeyList(first.Heavy), hot)
	}
	for _, seed := range []int64{1, 2, 3, 99} {
		res := skewjoin.DetectHeavyKeysTwoPhase(left, 0.30, skewjoin.SampleOptions{Ratio: 0.1, Seed: seed})
		if len(res.Heavy) != 1 || res.Heavy[0].Key != hot {
			t.Fatalf("seed %d detected %v", seed, heavyKeyList(res.Heavy))
		}
	}

	exact := skewjoin.DetectHeavyKeys(skewjoin.BuildHistogram(left), 0.30)
	if len(exact) != 1 || exact[0].Key != hot {
		t.Fatalf("exact histogram heavy = %v", heavyKeyList(exact))
	}
	parts := skewjoin.BuildPartitionStats(left, env.HashKey, 8)
	fromStats := skewjoin.HeavyKeysFromPartitionStats(parts, int64(len(left)), 0.30)
	if len(fromStats) != 1 || fromStats[0].Key != hot {
		t.Fatalf("partition-stats heavy = %v", heavyKeyList(fromStats))
	}

	// Strict > 0.30 boundary: exactly 300/1000 is not heavy; 301/1000 is.
	boundary := []skewjoin.Row[UserKey, Order]{}
	var id int64
	for i := 0; i < 300; i++ {
		id++
		boundary = append(boundary, skewjoin.Row[UserKey, Order]{ID: id, Key: UserKey{ID: 30}})
	}
	for i := 0; i < 301; i++ {
		id++
		boundary = append(boundary, skewjoin.Row[UserKey, Order]{ID: id, Key: UserKey{ID: 31}})
	}
	// Remaining 399 rows spread over 40 distinct keys (<= 10 rows each).
	for i := 0; i < 399; i++ {
		id++
		boundary = append(boundary, skewjoin.Row[UserKey, Order]{ID: id, Key: UserKey{ID: int64(40 + i%40)}})
	}
	heavy := skewjoin.DetectHeavyKeys(skewjoin.BuildHistogram(boundary), 0.30)
	if len(heavy) != 1 || heavy[0].Key != (UserKey{ID: 31}) {
		t.Fatalf("boundary detection = %v want only key 31", heavyKeyList(heavy))
	}
}

// TestUniformWorkloadPicksFullHash ensures the optimizer keeps the simple
// hash shuffle when no key is skewed, and that split routing equals hash.
func TestUniformWorkloadPicksFullHash(t *testing.T) {
	const workers = 4
	env := testEnv()
	rng := rand.New(rand.NewSource(303))
	var left []skewjoin.Row[UserKey, Order]
	var right []skewjoin.Row[UserKey, Account]
	var lid, rid int64
	for k := int64(0); k < 100; k++ {
		for i := 0; i < 80; i++ {
			lid++
			left = append(left, skewjoin.Row[UserKey, Order]{ID: lid, Key: UserKey{ID: k}, Value: Order{Region: regionFor(rng)}})
		}
		for i := 0; i < 4; i++ {
			rid++
			right = append(right, skewjoin.Row[UserKey, Account]{ID: rid, Key: UserKey{ID: k}, Value: Account{Name: "u"}})
		}
	}
	planner := newTestPlanner(t, workers, func(cfg *skewjoin.Config[UserKey, Order, Account]) {
		cfg.Detection = skewjoin.DetectExactHistogram
	})
	plan, err := planner.Plan(left, right)
	if err != nil {
		t.Fatal(err)
	}
	if len(plan.Analysis.Heavy) != 0 {
		t.Fatalf("uniform data produced heavy keys %v", heavyKeyList(plan.Analysis.Heavy))
	}
	if plan.Strategy != skewjoin.StrategyFullHash {
		t.Fatalf("uniform strategy=%s want full_hash_shuffle", plan.Strategy)
	}
	runAndCompare(t, planner, env, left, right, plan.Strategy, map[UserKey]struct{}{}, workers)

	fh := plan.Costs[skewjoin.StrategyFullHash]
	sb := plan.Costs[skewjoin.StrategySplitBroadcast]
	if fh.NetworkBytes != sb.NetworkBytes || fh.MaxWorkerMemoryBytes != sb.MaxWorkerMemoryBytes {
		t.Fatalf("empty-heavy split cost should equal hash cost: fh=%+v sb=%+v", fh, sb)
	}
}

// TestMemoryLimitAndForce exercises selection constraints and forcing.
func TestMemoryLimitAndForce(t *testing.T) {
	left, right, hot := genExtreme90()
	env := testEnv()

	t.Run("limit rejects every plan", func(t *testing.T) {
		planner := newTestPlanner(t, 8, func(cfg *skewjoin.Config[UserKey, Order, Account]) {
			cfg.Selection.MemoryLimitBytes = 1024 // nothing can fit
		})
		plan, err := planner.Plan(left, right)
		if err != nil {
			t.Fatal(err)
		}
		if !strings.Contains(plan.Reason, "memory limit") {
			t.Fatalf("reason %q does not mention memory limit", plan.Reason)
		}
		if plan.Costs[plan.Strategy].Feasible {
			t.Fatal("all plans exceed the 1KiB limit; chosen plan must be marked infeasible")
		}
	})

	t.Run("limit forces split broadcast", func(t *testing.T) {
		probe := newTestPlanner(t, 8, nil)
		probePlan, err := probe.Plan(left, right)
		if err != nil {
			t.Fatal(err)
		}
		splitMem := probePlan.Costs[skewjoin.StrategySplitBroadcast].MaxWorkerMemoryBytes
		hashMem := probePlan.Costs[skewjoin.StrategyFullHash].MaxWorkerMemoryBytes
		limit := splitMem + (hashMem-splitMem)/2
		planner := newTestPlanner(t, 8, func(cfg *skewjoin.Config[UserKey, Order, Account]) {
			cfg.Selection.MemoryLimitBytes = limit
		})
		plan, err := planner.Plan(left, right)
		if err != nil {
			t.Fatal(err)
		}
		if plan.Strategy != skewjoin.StrategySplitBroadcast {
			t.Fatalf("under limit %d chose %s; costs=%s", limit, plan.Strategy, costDump(plan.Costs))
		}
		if !plan.Costs[skewjoin.StrategySplitBroadcast].Feasible {
			t.Fatal("split plan must fit the limit")
		}
		if plan.Costs[skewjoin.StrategyFullHash].Feasible {
			t.Fatal("full hash hotspot must exceed the limit")
		}
		heavy := keySet([]UserKey{hot})
		runAndCompare(t, planner, env, left, right, plan.Strategy, heavy, 8)
	})

	for _, forced := range skewjoin.AllStrategies {
		p2 := newTestPlanner(t, 8, func(cfg *skewjoin.Config[UserKey, Order, Account]) {
			cfg.Selection.Force = forced
		})
		plan2, err := p2.Plan(left, right)
		if err != nil {
			t.Fatal(err)
		}
		if plan2.Strategy != forced {
			t.Fatalf("force %s got %s", forced, plan2.Strategy)
		}
		heavy := keySet([]UserKey{hot})
		runAndCompare(t, p2, env, left, right, forced, heavy, 8)
	}
}

// TestContextCancellation ensures Execute honors an already-canceled context.
func TestContextCancellation(t *testing.T) {
	left, right, _ := genExtreme90()
	planner := newTestPlanner(t, 8, nil)
	plan, err := planner.Plan(left, right)
	if err != nil {
		t.Fatal(err)
	}
	cluster := skewjoin.NewCluster(testEnv())
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if _, err := cluster.Execute(ctx, plan.Distribution); err != context.Canceled {
		t.Fatalf("expected context.Canceled, got %v", err)
	}
}

// TestRandomizedEquivalence runs many random shapes (including W=1 and empty
// sides) through auto planning and forced split routing.
func TestRandomizedEquivalence(t *testing.T) {
	env := testEnv()
	for iteration := 0; iteration < 20; iteration++ {
		seed := int64(500 + iteration)
		rng := rand.New(rand.NewSource(seed))
		workers := 1 + rng.Intn(6)
		universe := 1 + rng.Intn(8)
		leftN := 100 + rng.Intn(900)
		rightN := rng.Intn(220)

		pickKey := func() UserKey {
			if rng.Float64() < 0.7 {
				return UserKey{ID: 0} // recurring hot key
			}
			return UserKey{ID: int64(1 + rng.Intn(universe))}
		}
		var left []skewjoin.Row[UserKey, Order]
		var right []skewjoin.Row[UserKey, Account]
		for i := 0; i < leftN; i++ {
			left = append(left, skewjoin.Row[UserKey, Order]{
				ID: int64(i + 1), Key: pickKey(), Value: Order{Region: "r"},
			})
		}
		for i := 0; i < rightN; i++ {
			right = append(right, skewjoin.Row[UserKey, Account]{
				ID: int64(i + 1), Key: pickKey(), Value: Account{Name: "n"},
			})
		}

		planner := newTestPlanner(t, workers, func(cfg *skewjoin.Config[UserKey, Order, Account]) {
			cfg.Detection = skewjoin.DetectExactHistogram
			cfg.Sample.Seed = seed
		})
		plan, err := planner.Plan(left, right)
		if err != nil {
			t.Fatalf("iter %d Plan: %v", iteration, err)
		}
		heavy := map[UserKey]struct{}{}
		for _, h := range plan.Analysis.Heavy {
			heavy[h.Key] = struct{}{}
		}
		runAndCompare(t, planner, env, left, right, plan.Strategy, heavy, workers)
		runAndCompare(t, planner, env, left, right, skewjoin.StrategySplitBroadcast, heavy, workers)
	}
}

// TestConcurrentRepeatedRuns exercises the parallel cluster repeatedly so the
// race detector has broad coverage.
func TestConcurrentRepeatedRuns(t *testing.T) {
	left, right, _ := genExtreme90()
	planner := newTestPlanner(t, 8, nil)
	plan, err := planner.Plan(left, right)
	if err != nil {
		t.Fatal(err)
	}
	env := testEnv()
	for i := 0; i < 5; i++ {
		result, err := skewjoin.NewCluster(env).Execute(context.Background(), plan.Distribution)
		if err != nil {
			t.Fatalf("run %d: %v", i, err)
		}
		ref := skewjoin.ReferenceJoin(left, right)
		if !skewjoin.PairMultisetEqual(result.Matches, ref) {
			t.Fatalf("run %d mismatch", i)
		}
	}
}

func heavyKeyList(heavy []skewjoin.HeavyKey[UserKey]) []UserKey {
	out := make([]UserKey, len(heavy))
	for i, h := range heavy {
		out[i] = h.Key
	}
	sort.Slice(out, func(i, j int) bool { return out[i].String() < out[j].String() })
	return out
}

func costDump(costs map[skewjoin.StrategyKind]skewjoin.Cost) string {
	var sb []string
	for _, s := range skewjoin.AllStrategies {
		c := costs[s]
		sb = append(sb, string(s)+"{net="+itoa(c.NetworkBytes)+
			" maxMem="+itoa(c.MaxWorkerMemoryBytes)+
			" maxRows="+itoa(c.MaxWorkerRows)+
			" imb="+ftoa(c.MaxRowImbalance)+"}")
	}
	return strings.Join(sb, " ")
}

func ftoa(f float64) string {
	return strconv.FormatFloat(f, 'f', 2, 64)
}

func min64(a, b int64) int64 {
	if a < b {
		return a
	}
	return b
}

func max64(a, b int64) int64 {
	if a > b {
		return a
	}
	return b
}
