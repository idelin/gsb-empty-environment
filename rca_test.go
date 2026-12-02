package rca_test

import (
	"reflect"
	"strings"
	"testing"
	"time"

	"prescreen.local/ps-3c4e3c3b12"
)

var rcaT0 = time.Date(2026, 12, 3, 10, 0, 0, 0, time.UTC)

func rcaNewConfig() *rca.Config {
	cfg := rca.DefaultConfig()
	cfg.Now = rcaT0.Add(10 * time.Minute)
	cfg.TopK = 10
	return &cfg
}

func rcaMustAnalyze(t *testing.T, g *rca.Graph, cfg *rca.Config) *rca.Result {
	t.Helper()
	res, err := rca.Analyze(g, cfg)
	if err != nil {
		t.Fatalf("rca.Analyze returned error: %v", err)
	}
	return res
}

func rcaRootByID(t *testing.T, res *rca.Result, id string) rca.RootCause {
	t.Helper()
	rc, ok := res.RootByID(id)
	if !ok {
		t.Fatalf("node %q missing from ranking; ranked=%s", id, rcaRankedIDs(res.All))
	}
	return rc
}

func rcaRankedIDs(rcs []rca.RootCause) string {
	ids := make([]string, len(rcs))
	for i, rc := range rcs {
		ids[i] = rc.NodeID
	}
	return "[" + strings.Join(ids, " ") + "]"
}

type rcaRankSig struct {
	Rank  int
	ID    string
	Score float64
}

func rcaSignature(res *rca.Result) []rcaRankSig {
	out := make([]rcaRankSig, 0, len(res.All))
	for _, rc := range res.All {
		out = append(out, rcaRankSig{Rank: rc.Rank, ID: rc.NodeID, Score: rc.Score})
	}
	return out
}

func rcaMaxF(a, b float64) float64 {
	if a > b {
		return a
	}
	return b
}

// rcaChainGraph builds a classic cascade: web -> gateway -> order -> mysql.
// The database is the earliest anomaly and carries a release change; the
// upstream nodes only show propagated errors.
func rcaChainGraph() *rca.Graph {
	return &rca.Graph{
		Nodes: []rca.Node{
			{ID: "web", ErrorRate: 0.30, P99Deviation: 0.55, Saturation: 0.55,
				AnomalyAt: rcaT0.Add(90 * time.Second)},
			{ID: "gateway", ErrorRate: 0.22, P99Deviation: 0.30, Saturation: 0.60,
				AnomalyAt: rcaT0.Add(60 * time.Second)},
			{ID: "order", ErrorRate: 0.50, P99Deviation: 0.12, Saturation: 0.62,
				AnomalyAt: rcaT0.Add(30 * time.Second)},
			{ID: "mysql", ErrorRate: 0.92, P99Deviation: 2.50, Saturation: 0.98,
				AnomalyAt: rcaT0,
				Changes: []rca.ChangeEvent{{
					Time: rcaT0.Add(-2 * time.Minute), Kind: rca.ChangeRelease,
					Description: "mysql 8.0.36 rolling upgrade",
				}}},
		},
		Edges: []rca.Edge{
			{Caller: "web", Callee: "gateway", Traffic: 1},
			{Caller: "gateway", Callee: "order", Traffic: 1, RetryFactor: 2},
			{Caller: "order", Callee: "mysql", Traffic: 1, RetryFactor: 3},
		},
	}
}

func TestRCAChainCascadeRootIsDeepestDependency(t *testing.T) {
	res := rcaMustAnalyze(t, rcaChainGraph(), rcaNewConfig())

	if len(res.All) != 4 {
		t.Fatalf("want 4 anomalous candidates, got %d: %s", len(res.All), rcaRankedIDs(res.All))
	}
	if res.Ranked[0].NodeID != "mysql" {
		t.Fatalf("top root = %q, want mysql; ordering=%s", res.Ranked[0].NodeID, rcaRankedIDs(res.All))
	}

	mysql := rcaRootByID(t, res, "mysql")
	order := rcaRootByID(t, res, "order")
	gateway := rcaRootByID(t, res, "gateway")
	web := rcaRootByID(t, res, "web")

	if mysql.Score < 0.80 {
		t.Errorf("mysql root score too low: %.3f", mysql.Score)
	}
	if mysql.PurePropagation {
		t.Error("the true root mysql must not be classified as pure propagation")
	}
	if !order.PurePropagation {
		t.Errorf("order should be penalized as pure propagation (explain=%.2f ownLat=%.2f)",
			order.ExplainFraction, rcaMaxF(order.Signals.LatencyComponent, order.Signals.SaturationComponent))
	}
	if !gateway.PurePropagation {
		t.Errorf("gateway should be penalized as pure propagation (explain=%.2f)", gateway.ExplainFraction)
	}
	for _, mid := range []rca.RootCause{order, gateway, web} {
		if mid.Score >= mysql.Score*0.30 {
			t.Errorf("propagator %s score %.3f is too close to root mysql %.3f", mid.NodeID, mid.Score, mysql.Score)
		}
	}

	if len(res.FilteredEdges) != 0 {
		t.Errorf("causal chain has no time-violating edges, got %+v", res.FilteredEdges)
	}
	if len(res.SCCs) != 4 {
		t.Errorf("chain must condense into 4 singleton SCCs, got %d", len(res.SCCs))
	}
	for _, s := range res.SCCs {
		if s.Cyclic {
			t.Errorf("chain SCC %d unexpectedly cyclic", s.ID)
		}
	}

	if got := strings.Join(mysql.Evidence.Path, "->"); got != "web->gateway->order->mysql" {
		t.Errorf("evidence path = %q, want web->gateway->order->mysql", got)
	}
	if len(mysql.Evidence.Edges) != 3 {
		t.Fatalf("evidence hops = %d, want 3", len(mysql.Evidence.Edges))
	}
	if mysql.Evidence.Edges[2].RetryFactor != 3 || mysql.Evidence.Edges[2].CausalWeight != 3 {
		t.Errorf("last evidence hop must carry retry amplification 3x, got %+v", mysql.Evidence.Edges[2])
	}
	if mysql.TopChange == nil || mysql.TopChange.Kind != rca.ChangeRelease || mysql.ChangeScore < 0.80 {
		t.Errorf("mysql release prior missing or weak: change=%+v decay=%.3f", mysql.TopChange, mysql.ChangeScore)
	}
	if !res.Stats.WalkConverged {
		t.Errorf("node walk did not converge in %d steps", res.Stats.WalkIterations)
	}

	res2 := rcaMustAnalyze(t, rcaChainGraph(), rcaNewConfig())
	if !reflect.DeepEqual(rcaSignature(res), rcaSignature(res2)) {
		t.Errorf("non-deterministic ranking:\nrun1=%v\nrun2=%v", rcaSignature(res), rcaSignature(res2))
	}
}

// rcaFanInGraph builds four callers fanning into one shared redis with retry
// amplification; redis is saturated and has a config change.
func rcaFanInGraph() *rca.Graph {
	type callerSpec struct {
		id  string
		at  time.Duration
		err float64
	}
	callers := []callerSpec{
		{"caller-api", 60 * time.Second, 0.18},
		{"caller-order", 50 * time.Second, 0.22},
		{"caller-user", 70 * time.Second, 0.15},
		{"caller-pay", 45 * time.Second, 0.25},
	}
	nodes := []rca.Node{{
		ID: "redis", ErrorRate: 0.88, P99Deviation: 2.20, Saturation: 0.99,
		AnomalyAt: rcaT0,
		Changes: []rca.ChangeEvent{{
			Time: rcaT0.Add(-3 * time.Minute), Kind: rca.ChangeConfig,
			Description: "maxmemory-policy switched to noeviction",
		}},
	}}
	edges := make([]rca.Edge, 0, len(callers))
	for _, c := range callers {
		nodes = append(nodes, rca.Node{
			ID: c.id, ErrorRate: c.err, P99Deviation: 0.10, Saturation: 0.50,
			AnomalyAt: rcaT0.Add(c.at),
		})
		edges = append(edges, rca.Edge{Caller: c.id, Callee: "redis", Traffic: 1, RetryFactor: 3})
	}
	return &rca.Graph{Nodes: nodes, Edges: edges}
}

func TestRCAFanInRetryAmplificationPicksSharedDependency(t *testing.T) {
	cfg := rcaNewConfig()
	cfg.TopK = 3
	res := rcaMustAnalyze(t, rcaFanInGraph(), cfg)

	if len(res.Ranked) != 3 {
		t.Fatalf("TopK=3 but returned %d: %s", len(res.Ranked), rcaRankedIDs(res.Ranked))
	}
	if len(res.All) != 5 {
		t.Fatalf("want 5 candidates, got %d", len(res.All))
	}
	if res.Ranked[0].NodeID != "redis" {
		t.Fatalf("fan-in top root = %q, want redis; ordering=%s", res.Ranked[0].NodeID, rcaRankedIDs(res.All))
	}

	redis := rcaRootByID(t, res, "redis")
	if redis.Signals.SaturationComponent < 0.99 {
		t.Errorf("redis saturation component = %.2f, want ~1", redis.Signals.SaturationComponent)
	}
	if redis.ChangeScore < 0.60 || redis.TopChange == nil || redis.TopChange.Kind != rca.ChangeConfig {
		t.Errorf("redis config prior weak/missing: decay=%.3f change=%+v", redis.ChangeScore, redis.TopChange)
	}

	for _, id := range []string{"caller-api", "caller-order", "caller-user", "caller-pay"} {
		c := rcaRootByID(t, res, id)
		if !c.PurePropagation {
			t.Errorf("%s should be pure propagation (explain=%.2f)", id, c.ExplainFraction)
		}
		if c.Score >= redis.Score*0.20 {
			t.Errorf("fan-in caller %s score %.3f too close to redis %.3f", id, c.Score, redis.Score)
		}
		if c.WalkScore >= redis.WalkScore {
			t.Errorf("fan-in caller %s walk %.4f should stay below redis %.4f", id, c.WalkScore, redis.WalkScore)
		}
	}

	if len(res.SCCs) != 5 {
		t.Errorf("fan-in DAG must have 5 singleton SCCs, got %d", len(res.SCCs))
	}
	for _, s := range res.SCCs {
		if s.Cyclic {
			t.Errorf("fan-in graph must be acyclic, SCC#%d cyclic", s.ID)
		}
	}
	if len(res.FilteredEdges) != 0 {
		t.Errorf("all fan-in timestamps are causal, got filtered %+v", res.FilteredEdges)
	}

	// The latest-alert caller is caller-user; its hop to redis must carry
	// the 3x retry amplification into the evidence chain.
	if len(redis.Evidence.Path) != 2 || redis.Evidence.Path[0] != "caller-user" || redis.Evidence.Path[1] != "redis" {
		t.Errorf("redis evidence path = %v, want [caller-user redis]", redis.Evidence.Path)
	}
	hop := redis.Evidence.Edges[0]
	if hop.RetryFactor != 3 || hop.CausalWeight != 3 || !hop.TimeCausal {
		t.Errorf("amplification hop evidence wrong: %+v", hop)
	}
}

// rcaRingGraph is a cyclic call ring gateway -> auth -> db -> gateway. The db
// node is the genuine root (strongest intrinsic signals + release change and
// earliest onset). The edge db->gateway is time-inverted but stays inside the
// SCC and must not be deleted or cause a loop.
func rcaRingGraph() *rca.Graph {
	return &rca.Graph{
		Nodes: []rca.Node{
			{ID: "ring-gateway", ErrorRate: 0.35, P99Deviation: 0.18, Saturation: 0.50,
				AnomalyAt: rcaT0.Add(50 * time.Second)},
			{ID: "ring-auth", ErrorRate: 0.40, P99Deviation: 0.15, Saturation: 0.55,
				AnomalyAt: rcaT0.Add(25 * time.Second)},
			{ID: "ring-db", ErrorRate: 0.90, P99Deviation: 2.00, Saturation: 0.97,
				AnomalyAt: rcaT0,
				Changes: []rca.ChangeEvent{{
					Time: rcaT0.Add(-2 * time.Minute), Kind: rca.ChangeRelease,
					Description: "ring database hotfix",
				}}},
		},
		Edges: []rca.Edge{
			{Caller: "ring-gateway", Callee: "ring-auth"},
			{Caller: "ring-auth", Callee: "ring-db"},
			{Caller: "ring-db", Callee: "ring-gateway"},
		},
	}
}

func TestRCARingCycleTerminatesAndRanksTrueRoot(t *testing.T) {
	g := rcaRingGraph()
	cfg := rcaNewConfig()

	done := make(chan *rca.Result, 1)
	errCh := make(chan error, 1)
	go func() {
		res, err := rca.Analyze(g, cfg)
		if err != nil {
			errCh <- err
			return
		}
		done <- res
	}()

	var res *rca.Result
	select {
	case err := <-errCh:
		t.Fatalf("Analyze on ring failed: %v", err)
	case res = <-done:
	case <-time.After(5 * time.Second):
		t.Fatal("Analyze hung on cyclic ring graph (no termination guarantee)")
	}

	if len(res.SCCs) != 1 {
		t.Fatalf("ring must collapse to exactly 1 SCC, got %d: %+v", len(res.SCCs), res.SCCs)
	}
	scc := res.SCCs[0]
	if !scc.Cyclic {
		t.Error("the single ring SCC must be marked cyclic")
	}
	wantMembers := []string{"ring-auth", "ring-db", "ring-gateway"}
	if !reflect.DeepEqual(scc.Members, wantMembers) {
		t.Errorf("SCC members = %v, want %v", scc.Members, wantMembers)
	}

	if res.Ranked[0].NodeID != "ring-db" {
		t.Fatalf("ring top root = %q, want ring-db; ordering=%s", res.Ranked[0].NodeID, rcaRankedIDs(res.All))
	}
	db := rcaRootByID(t, res, "ring-db")
	auth := rcaRootByID(t, res, "ring-auth")
	gw := rcaRootByID(t, res, "ring-gateway")
	if !db.InCycle {
		t.Error("ring-db must be annotated InCycle")
	}
	if db.PurePropagation {
		t.Error("ring-db with strong own signals/change must not be pure propagation")
	}
	if db.ChangeScore < 0.80 {
		t.Errorf("ring-db change decay = %.3f", db.ChangeScore)
	}
	if db.Score < 0.80 {
		t.Errorf("ring-db score too low: %.3f", db.Score)
	}
	if auth.Score >= db.Score*0.75 || gw.Score >= db.Score*0.75 {
		t.Errorf("ring symptom nodes outrank root too closely: db=%.3f auth=%.3f gw=%.3f",
			db.Score, auth.Score, gw.Score)
	}
	// The time-inverted ring edge is intra-SCC and must be retained.
	if len(res.FilteredEdges) != 0 {
		t.Errorf("intra-SCC ring edges must not be removed by temporal filter: %+v", res.FilteredEdges)
	}
	if !res.Stats.WalkConverged {
		t.Errorf("ring walk did not converge within %d steps", res.Stats.WalkIterations)
	}

	wantPath := "ring-gateway->ring-auth->ring-db"
	if got := strings.Join(db.Evidence.Path, "->"); got != wantPath {
		t.Errorf("ring evidence path = %q, want %q", got, wantPath)
	}

	res2 := rcaMustAnalyze(t, rcaRingGraph(), rcaNewConfig())
	if !reflect.DeepEqual(rcaSignature(res), rcaSignature(res2)) {
		t.Errorf("ring ranking non-deterministic:\n%v\n%v", rcaSignature(res), rcaSignature(res2))
	}
}

// rcaDualRootGraph has two independent fault chains (payment release and
// search config) behind a common fan-out api-gateway, both starting at t0.
func rcaDualRootGraph() *rca.Graph {
	return &rca.Graph{
		Nodes: []rca.Node{
			{ID: "api-gw", ErrorRate: 0.30, P99Deviation: 0.50, Saturation: 0.50,
				AnomalyAt: rcaT0.Add(100 * time.Second)},
			{ID: "pay-entry", ErrorRate: 0.30, P99Deviation: 0.45, Saturation: 0.50,
				AnomalyAt: rcaT0.Add(70 * time.Second)},
			{ID: "pay-svc", ErrorRate: 0.50, P99Deviation: 0.12, Saturation: 0.60,
				AnomalyAt: rcaT0.Add(30 * time.Second)},
			{ID: "pay-db", ErrorRate: 0.95, P99Deviation: 2.60, Saturation: 0.99,
				AnomalyAt: rcaT0,
				Changes: []rca.ChangeEvent{{
					Time: rcaT0.Add(-1 * time.Minute), Kind: rca.ChangeRelease,
					Description: "payment database release",
				}}},
			{ID: "search-entry", ErrorRate: 0.28, P99Deviation: 0.40, Saturation: 0.50,
				AnomalyAt: rcaT0.Add(80 * time.Second)},
			{ID: "search-svc", ErrorRate: 0.48, P99Deviation: 0.10, Saturation: 0.60,
				AnomalyAt: rcaT0.Add(40 * time.Second)},
			{ID: "search-cache", ErrorRate: 0.85, P99Deviation: 2.10, Saturation: 0.96,
				AnomalyAt: rcaT0,
				Changes: []rca.ChangeEvent{{
					Time: rcaT0.Add(-8 * time.Minute), Kind: rca.ChangeConfig,
					Description: "search cache config push",
				}}},
		},
		Edges: []rca.Edge{
			{Caller: "api-gw", Callee: "pay-entry"},
			{Caller: "api-gw", Callee: "search-entry"},
			{Caller: "pay-entry", Callee: "pay-svc"},
			{Caller: "pay-svc", Callee: "pay-db", RetryFactor: 2},
			{Caller: "search-entry", Callee: "search-svc"},
			{Caller: "search-svc", Callee: "search-cache", RetryFactor: 2},
		},
	}
}

func TestRCADualConcurrentRootCauses(t *testing.T) {
	cfg := rcaNewConfig()
	cfg.TopK = 2
	res := rcaMustAnalyze(t, rcaDualRootGraph(), cfg)

	if len(res.Ranked) != 2 {
		t.Fatalf("TopK=2 returned %d: %s", len(res.Ranked), rcaRankedIDs(res.Ranked))
	}
	gotSet := map[string]bool{res.Ranked[0].NodeID: true, res.Ranked[1].NodeID: true}
	if !gotSet["pay-db"] || !gotSet["search-cache"] {
		t.Fatalf("Top-2 = %s, want both pay-db and search-cache", rcaRankedIDs(res.Ranked))
	}
	// pay-db has the fresher, stronger change and slightly higher metrics.
	if res.Ranked[0].NodeID != "pay-db" {
		t.Errorf("stronger root should rank first: got %s, want pay-db", res.Ranked[0].NodeID)
	}

	pay := rcaRootByID(t, res, "pay-db")
	search := rcaRootByID(t, res, "search-cache")
	if pay.TopChange == nil || pay.TopChange.Kind != rca.ChangeRelease {
		t.Error("pay-db missing release evidence")
	}
	if search.TopChange == nil || search.TopChange.Kind != rca.ChangeConfig {
		t.Error("search-cache missing config evidence")
	}
	if pay.Score <= search.Score {
		t.Errorf("pay-db score %.3f should exceed search-cache %.3f", pay.Score, search.Score)
	}
	if search.Score < 0.60 {
		t.Errorf("second root score %.3f too low", search.Score)
	}

	for _, id := range []string{"api-gw", "pay-entry", "pay-svc", "search-entry", "search-svc"} {
		rc := rcaRootByID(t, res, id)
		if rc.Score >= search.Score*0.5 {
			t.Errorf("intermediate %s score %.3f must stay well below roots (search=%.3f)", id, rc.Score, search.Score)
		}
	}
	if !rcaRootByID(t, res, "pay-svc").PurePropagation {
		t.Error("pay-svc should be flagged pure propagation")
	}
	if !rcaRootByID(t, res, "search-svc").PurePropagation {
		t.Error("search-svc should be flagged pure propagation")
	}

	if got := strings.Join(pay.Evidence.Path, "->"); got != "api-gw->pay-entry->pay-svc->pay-db" {
		t.Errorf("pay evidence path = %q", got)
	}
	if got := strings.Join(search.Evidence.Path, "->"); got != "api-gw->search-entry->search-svc->search-cache" {
		t.Errorf("search evidence path = %q", got)
	}
}

// rcaTemporalGraph adds a noise branch frontend -> late-dep whose anomaly
// starts 15 minutes AFTER the frontend alert. The edge must be filtered and
// must not appear in the true root evidence chain.
func rcaTemporalGraph() *rca.Graph {
	return &rca.Graph{
		Nodes: []rca.Node{
			{ID: "frontend", ErrorRate: 0.30, P99Deviation: 0.50, Saturation: 0.50,
				AnomalyAt: rcaT0.Add(60 * time.Second)},
			{ID: "real-db", ErrorRate: 0.95, P99Deviation: 2.50, Saturation: 0.99,
				AnomalyAt: rcaT0,
				Changes:   []rca.ChangeEvent{{Time: rcaT0.Add(-2 * time.Minute), Kind: rca.ChangeRelease}}},
			{ID: "late-dep", ErrorRate: 0.12, P99Deviation: 0.05, Saturation: 0.40,
				AnomalyAt: rcaT0.Add(15 * time.Minute)},
		},
		Edges: []rca.Edge{
			{Caller: "frontend", Callee: "real-db"},
			{Caller: "frontend", Callee: "late-dep"},
		},
	}
}

func TestRCATemporalCausalFilterRemovesLateDownstreamEdge(t *testing.T) {
	cfg := rcaNewConfig()
	cfg.TopK = 2
	res := rcaMustAnalyze(t, rcaTemporalGraph(), cfg)

	if len(res.FilteredEdges) != 1 {
		t.Fatalf("want exactly 1 filtered edge, got %+v", res.FilteredEdges)
	}
	fe := res.FilteredEdges[0]
	if fe.Caller != "frontend" || fe.Callee != "late-dep" || fe.ReasonCode != "time_causal_order" {
		t.Fatalf("unexpected filtered edge: %+v", fe)
	}

	if res.Ranked[0].NodeID != "real-db" {
		t.Fatalf("top = %q, want real-db; ordering=%s", res.Ranked[0].NodeID, rcaRankedIDs(res.All))
	}
	for _, rc := range res.Ranked {
		if rc.NodeID == "late-dep" {
			t.Errorf("late noise dependency must not be in TopK: %s", rcaRankedIDs(res.Ranked))
		}
	}

	db := rcaRootByID(t, res, "real-db")
	if got := strings.Join(db.Evidence.Path, "->"); got != "frontend->real-db" {
		t.Errorf("real-db path = %q, want frontend->real-db", got)
	}
	for _, hop := range db.Evidence.Edges {
		if hop.Callee == "late-dep" {
			t.Errorf("filtered noise edge leaked into evidence chain: %+v", hop)
		}
	}

	late := rcaRootByID(t, res, "late-dep")
	if late.Score >= db.Score*0.30 {
		t.Errorf("late noise node score %.3f should be far below real-db %.3f", late.Score, db.Score)
	}
	if late.WalkNorm > 0.10 {
		t.Errorf("filtered edge must cut walk attribution to late-dep, walkNorm=%.3f", late.WalkNorm)
	}
}

// Two identical isolated roots with shuffled input order must produce exactly
// equal scores and lexicographic ID tie-break.
func TestRCAEqualScoresTieBreakByNodeID(t *testing.T) {
	mkNode := func(id string) rca.Node {
		return rca.Node{
			ID: id, ErrorRate: 0.90, P99Deviation: 2.00, Saturation: 0.95,
			AnomalyAt: rcaT0,
			Changes:   []rca.ChangeEvent{{Time: rcaT0.Add(-time.Minute), Kind: rca.ChangeRelease}},
		}
	}
	g := &rca.Graph{Nodes: []rca.Node{mkNode("root-b"), mkNode("root-a")}}
	cfg := rcaNewConfig()
	cfg.TopK = 2
	res := rcaMustAnalyze(t, g, cfg)

	if len(res.Ranked) != 2 {
		t.Fatalf("want 2 ranked, got %d", len(res.Ranked))
	}
	if res.Ranked[0].NodeID != "root-a" || res.Ranked[1].NodeID != "root-b" {
		t.Fatalf("tie-break order = %s, want root-a before root-b", rcaRankedIDs(res.Ranked))
	}
	if res.Ranked[0].Score != res.Ranked[1].Score {
		t.Errorf("symmetric roots should have bit-equal scores: %.17f vs %.17f",
			res.Ranked[0].Score, res.Ranked[1].Score)
	}
}

func TestRCAValidationAndDegenerateInputs(t *testing.T) {
	if _, err := rca.Analyze(nil, nil); err == nil {
		t.Error("nil graph must return error")
	}
	bad := &rca.Graph{Nodes: []rca.Node{{ID: ""}}}
	if _, err := rca.Analyze(bad, nil); err == nil {
		t.Error("empty node ID must return error")
	}
	dup := &rca.Graph{Nodes: []rca.Node{{ID: "a"}, {ID: "a"}}}
	if _, err := rca.Analyze(dup, nil); err == nil {
		t.Error("duplicate node ID must return error")
	}

	// Edge referencing an undeclared endpoint is tolerated: the endpoint is
	// added as a neutral node and the declared anomalous node still ranks.
	g := &rca.Graph{
		Nodes: []rca.Node{{ID: "a", ErrorRate: 0.9, P99Deviation: 2, Saturation: 0.9, AnomalyAt: rcaT0}},
		Edges: []rca.Edge{{Caller: "a", Callee: "ghost"}},
	}
	res := rcaMustAnalyze(t, g, nil)
	if res.Ranked[0].NodeID != "a" {
		t.Errorf("implicit endpoint test top = %q", res.Ranked[0].NodeID)
	}
	foundWarn := false
	for _, w := range res.Warnings {
		if strings.Contains(w, "ghost") {
			foundWarn = true
		}
	}
	if !foundWarn {
		t.Errorf("expected warning about implicit node ghost, warnings=%v", res.Warnings)
	}

	// Fully healthy graph yields an empty ranking rather than an error.
	healthy := &rca.Graph{Nodes: []rca.Node{
		{ID: "healthy", ErrorRate: 0.001, P99Deviation: 0.05, Saturation: 0.3},
	}}
	res = rcaMustAnalyze(t, healthy, nil)
	if len(res.All) != 0 || len(res.Ranked) != 0 {
		t.Errorf("healthy graph should yield empty ranking, got All=%s", rcaRankedIDs(res.All))
	}
}

func TestRCAReportContainsEvidenceChain(t *testing.T) {
	res := rcaMustAnalyze(t, rcaChainGraph(), rcaNewConfig())
	report := res.String()
	for _, want := range []string{"mysql", "web -> gateway -> order -> mysql", "SCC", "Top root causes"} {
		if !strings.Contains(report, want) {
			t.Errorf("report missing %q", want)
		}
	}
}

// TestRCALargeRingBounded ensures a large cyclic graph terminates quickly and
// stays deterministic under the walk step cap.
func TestRCALargeRingBounded(t *testing.T) {
	const n = 500
	nodes := make([]rca.Node, n)
	edges := make([]rca.Edge, n)
	for i := 0; i < n; i++ {
		id := "n" + rcaPadID(i)
		nodes[i] = rca.Node{
			ID: id, ErrorRate: 0.3 + float64(i%10)*0.02, P99Deviation: 0.3,
			Saturation: 0.6, AnomalyAt: rcaT0.Add(time.Duration(i) * time.Second),
		}
		next := "n" + rcaPadID((i+1)%n)
		edges[i] = rca.Edge{Caller: id, Callee: next}
	}
	// Make one node the clear root with a change and max signals.
	rootID := "n000"
	nodes[0].ErrorRate = 0.99
	nodes[0].P99Deviation = 3.0
	nodes[0].Saturation = 1.0
	nodes[0].AnomalyAt = rcaT0
	nodes[0].Changes = []rca.ChangeEvent{{Time: rcaT0.Add(-time.Minute), Kind: rca.ChangeRelease}}

	cfg := rca.DefaultConfig()
	cfg.TopK = 5
	start := time.Now()
	res := rcaMustAnalyze(t, &rca.Graph{Nodes: nodes, Edges: edges}, &cfg)
	if elapsed := time.Since(start); elapsed > 10*time.Second {
		t.Fatalf("large ring analysis took %v", elapsed)
	}
	if len(res.SCCs) != 1 || !res.SCCs[0].Cyclic || len(res.SCCs[0].Members) != n {
		t.Fatalf("large ring should be one SCC of %d members, got %+v", n, res.SCCs)
	}
	if res.Ranked[0].NodeID != rootID {
		t.Fatalf("large ring top = %q, want %q", res.Ranked[0].NodeID, rootID)
	}
}

func rcaPadID(i int) string {
	if i < 10 {
		return "00" + string(rune('0'+i))
	}
	if i < 100 {
		return "0" + string(rune('0'+i/10)) + string(rune('0'+i%10))
	}
	return string(rune('0'+i/100)) + string(rune('0'+(i/10)%10)) + string(rune('0'+i%10))
}
