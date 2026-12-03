package apf_test

import (
	"errors"
	"fmt"
	"sync"
	"testing"
	"time"

	apf "prescreen.local/ps-6ab5742fca"
)

// ---------------------------------------------------------------------------
// Test helpers (unique apfTask prefix to avoid collisions with any added suite)
// ---------------------------------------------------------------------------

func apfTaskScheduler(t *testing.T, cfg apf.Config) *apf.Scheduler {
	t.Helper()
	s, err := apf.NewScheduler(cfg)
	if err != nil {
		t.Fatalf("NewScheduler: %v", err)
	}
	return s
}

func apfTaskCatchAllSchema(precedence int, level string) apf.FlowSchema {
	return apf.FlowSchema{
		Name:               "catch-all",
		MatchingPrecedence: precedence,
		PriorityLevel:      level,
		Rules: []apf.PolicyRule{{
			Subjects:         []apf.Subject{{Kind: apf.SubjectUser, Name: "*"}},
			ResourceRules:    []apf.ResourceRule{{}},
			NonResourceRules: []apf.NonResourceRule{{Paths: []string{"*"}}},
		}},
		Distinguisher: &apf.FlowDistinguisherMethod{Type: apf.DistinguisherByUser},
	}
}

func apfTaskQueues(queues, hand, limit int, seed uint64, quantum time.Duration) apf.QueuingConfig {
	return apf.QueuingConfig{
		Queues:           queues,
		HandSize:         hand,
		QueueLengthLimit: limit,
		ShardSeed:        seed,
		SeatQuantum:      quantum,
	}
}

func apfTaskContains(list []int, want int) bool {
	for _, v := range list {
		if v == want {
			return true
		}
	}
	return false
}

func apfTaskDisjoint(a, b []int) bool {
	for _, x := range a {
		if apfTaskContains(b, x) {
			return false
		}
	}
	return true
}

// apfTaskDrain advances virtual time until every handle is terminal or the
// step budget is exhausted, returning final infos in handle order.
func apfTaskDrain(t *testing.T, s *apf.Scheduler, hs []*apf.Handle, step time.Duration, maxSteps int) []apf.HandleInfo {
	t.Helper()
	for i := 0; i < maxSteps; i++ {
		allTerminal := true
		for _, h := range hs {
			if !h.Info().Terminal() {
				allTerminal = false
				break
			}
		}
		if allTerminal {
			break
		}
		s.Advance(step)
	}
	infos := make([]apf.HandleInfo, len(hs))
	for i, h := range hs {
		infos[i] = h.Info()
	}
	return infos
}

func apfTaskMustComplete(t *testing.T, infos []apf.HandleInfo) {
	t.Helper()
	for _, info := range infos {
		if info.State != apf.StateCompleted {
			t.Fatalf("request %d (%s) ended in state %s reason=%s err=%q",
				info.ID, info.FlowDistinguisher, info.State, info.Reason, info.Error)
		}
	}
}

// ---------------------------------------------------------------------------
// 1) Classification: precedence, subjects, resource/non-resource paths, ns
// ---------------------------------------------------------------------------

func TestAPFTaskClassifierPrecedenceAndMatching(t *testing.T) {
	schemas := []apf.FlowSchema{
		apfTaskCatchAllSchema(10000, "global"),
		{
			Name: "health", MatchingPrecedence: 1, PriorityLevel: "exempt",
			Rules: []apf.PolicyRule{{
				Subjects:         []apf.Subject{{Kind: apf.SubjectUser, Name: "*"}},
				NonResourceRules: []apf.NonResourceRule{{Paths: []string{"/healthz", "/livez"}}},
			}},
		},
		{
			Name: "admin-group", MatchingPrecedence: 2, PriorityLevel: "exempt",
			Rules: []apf.PolicyRule{{
				Subjects: []apf.Subject{{Kind: apf.SubjectGroup, Name: "system:masters"}},
			}},
			Distinguisher: &apf.FlowDistinguisherMethod{Type: apf.DistinguisherByUser},
		},
		{
			Name: "sa-controller", MatchingPrecedence: 5, PriorityLevel: "workload",
			Rules: []apf.PolicyRule{{
				Subjects: []apf.Subject{{Kind: apf.SubjectServiceAccount, Namespace: "team-a", Name: "controller"}},
			}},
			Distinguisher: &apf.FlowDistinguisherMethod{Type: apf.DistinguisherByNamespace},
		},
		{
			Name: "pods-team-a", MatchingPrecedence: 10, PriorityLevel: "tenant",
			Rules: []apf.PolicyRule{{
				Subjects: []apf.Subject{{Kind: apf.SubjectUser, Name: "alice"}},
				ResourceRules: []apf.ResourceRule{{
					APIGroups: []string{""}, Resources: []string{"pods"},
					Verbs: []string{"get", "list"}, Namespaces: []string{"team-a"},
				}},
			}},
			Distinguisher: &apf.FlowDistinguisherMethod{Type: apf.DistinguisherByNamespace},
		},
		{
			Name: "bob-high", MatchingPrecedence: 20, PriorityLevel: "bob-fast",
			Rules:         []apf.PolicyRule{{Subjects: []apf.Subject{{Kind: apf.SubjectUser, Name: "bob"}}}},
			Distinguisher: &apf.FlowDistinguisherMethod{Type: apf.DistinguisherByUser},
		},
		{
			Name: "bob-low", MatchingPrecedence: 100, PriorityLevel: "bob-slow",
			Rules: []apf.PolicyRule{{Subjects: []apf.Subject{{Kind: apf.SubjectUser, Name: "bob"}}}},
		},
	}
	levels := []apf.PriorityLevelConfig{
		{Name: "global", NominalSeats: 4},
		{Name: "exempt", NominalSeats: 4},
		{Name: "workload", NominalSeats: 4},
		{Name: "tenant", NominalSeats: 8},
		{Name: "bob-fast", NominalSeats: 2},
		{Name: "bob-slow", NominalSeats: 2},
	}
	s := apfTaskScheduler(t, apf.Config{Schemas: schemas, Levels: levels})

	cases := []struct {
		name        string
		req         apf.Request
		wantSchema  string
		wantLevel   string
		wantDisting string
	}{
		{
			name:       "non-resource health path wins over catch-all",
			req:        apf.Request{Username: "someone", NonResourcePath: "/healthz"},
			wantSchema: "health", wantLevel: "exempt", wantDisting: "",
		},
		{
			name:       "non-resource exact path miss falls to catch-all",
			req:        apf.Request{Username: "someone", NonResourcePath: "/debug/pprof"},
			wantSchema: "catch-all", wantLevel: "global", wantDisting: "someone",
		},
		{
			name:       "group subject match",
			req:        apf.Request{Username: "root", Groups: []string{"system:authenticated", "system:masters"}},
			wantSchema: "admin-group", wantLevel: "exempt", wantDisting: "root",
		},
		{
			name: "service account canonical username form",
			req: apf.Request{Username: "system:serviceaccount:team-a:controller",
				Resource: "deployments", Namespace: "team-a"},
			wantSchema: "sa-controller", wantLevel: "workload", wantDisting: "team-a",
		},
		{
			name: "service account explicit fields",
			req: apf.Request{ServiceAccountNamespace: "team-a", ServiceAccountName: "controller",
				Username: "system:serviceaccount:team-a:controller", Namespace: "team-a"},
			wantSchema: "sa-controller", wantLevel: "workload", wantDisting: "team-a",
		},
		{
			name: "resource rule exact namespace match",
			req: apf.Request{Username: "alice", APIGroup: "", Resource: "pods",
				Verb: "list", Namespace: "team-a"},
			wantSchema: "pods-team-a", wantLevel: "tenant", wantDisting: "team-a",
		},
		{
			name: "resource rule namespace miss falls through",
			req: apf.Request{Username: "alice", APIGroup: "", Resource: "pods",
				Verb: "list", Namespace: "team-b"},
			wantSchema: "catch-all", wantLevel: "global", wantDisting: "alice",
		},
		{
			name: "resource verb miss falls through",
			req: apf.Request{Username: "alice", APIGroup: "", Resource: "pods",
				Verb: "delete", Namespace: "team-a"},
			wantSchema: "catch-all", wantLevel: "global", wantDisting: "alice",
		},
		{
			name:       "lower MatchingPrecedence wins for same subject",
			req:        apf.Request{Username: "bob"},
			wantSchema: "bob-high", wantLevel: "bob-fast", wantDisting: "bob",
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got, ok := s.Classify(tc.req)
			if !ok {
				t.Fatal("expected a match")
			}
			if got.FlowSchemaName != tc.wantSchema {
				t.Errorf("schema = %q, want %q", got.FlowSchemaName, tc.wantSchema)
			}
			if got.PriorityLevelName != tc.wantLevel {
				t.Errorf("level = %q, want %q", got.PriorityLevelName, tc.wantLevel)
			}
			if got.FlowDistinguisher != tc.wantDisting {
				t.Errorf("distinguisher = %q, want %q", got.FlowDistinguisher, tc.wantDisting)
			}
		})
	}

	// Classifier-level check with no schemas.
	empty := apf.NewClassifier(nil)
	if _, _, ok := empty.Classify(apf.Request{Username: "x"}); ok {
		t.Fatal("empty classifier must not match")
	}
}

func TestAPFTaskAdmissionErrorsAndConfigValidation(t *testing.T) {
	// No schemas and no default level -> ErrNoFlowSchema.
	s := apfTaskScheduler(t, apf.Config{Levels: []apf.PriorityLevelConfig{{Name: "only", NominalSeats: 1}}})
	_, err := s.Admit(apf.Request{Username: "nobody"})
	if !errors.Is(err, apf.ErrNoFlowSchema) {
		t.Fatalf("want ErrNoFlowSchema, got %v", err)
	}
	var ae *apf.AdmissionError
	if !errors.As(err, &ae) || ae.Reason != apf.ReasonNoFlowSchema {
		t.Fatalf("unexpected admission error: %v", err)
	}

	// Dangling schema reference is a config error.
	if _, err := apf.NewScheduler(apf.Config{
		Schemas: []apf.FlowSchema{{Name: "fs", PriorityLevel: "missing"}},
		Levels:  []apf.PriorityLevelConfig{{Name: "only", NominalSeats: 1}},
	}); !errors.Is(err, apf.ErrInvalidConfig) {
		t.Fatalf("want ErrInvalidConfig for dangling level, got %v", err)
	}

	// LendablePercent out of range.
	if _, err := apf.NewScheduler(apf.Config{
		Levels: []apf.PriorityLevelConfig{{Name: "bad", NominalSeats: 1, LendablePercent: 120}},
	}); !errors.Is(err, apf.ErrInvalidConfig) {
		t.Fatalf("want ErrInvalidConfig for lendable pct, got %v", err)
	}

	// Unknown handle completion.
	if err := s.Complete(999999); !errors.Is(err, apf.ErrNotFound) {
		t.Fatalf("want ErrNotFound, got %v", err)
	}
	if _, ok := s.Info(999999); ok {
		t.Fatal("Info on unknown id must return false")
	}
}

// ---------------------------------------------------------------------------
// Shuffle sharding determinism and lightest-queue selection
// ---------------------------------------------------------------------------

func TestAPFTaskShardHandDeterministic(t *testing.T) {
	sel, err := apf.NewShardSelector(8, 3, 12345)
	if err != nil {
		t.Fatal(err)
	}
	first := sel.HandFor("tenant-alpha")
	second := sel.HandFor("tenant-alpha")
	if fmt.Sprint(first) != fmt.Sprint(second) {
		t.Fatalf("hand not deterministic: %v vs %v", first, second)
	}
	if len(first) != 3 {
		t.Fatalf("hand length = %d, want 3", len(first))
	}
	seen := map[int]bool{}
	for _, q := range first {
		if q < 0 || q >= 8 {
			t.Fatalf("queue index %d out of range", q)
		}
		if seen[q] {
			t.Fatalf("duplicate queue %d in hand %v", q, first)
		}
		seen[q] = true
	}

	// Same seed => same mapping across selector instances.
	other, _ := apf.NewShardSelector(8, 3, 12345)
	if fmt.Sprint(other.HandFor("tenant-alpha")) != fmt.Sprint(first) {
		t.Fatal("same seed must produce identical hands")
	}

	// handSize == queues yields a permutation of every shard.
	full, _ := apf.NewShardSelector(4, 0, 1)
	perm := full.HandFor("d")
	if len(perm) != 4 {
		t.Fatalf("full hand len = %d", len(perm))
	}
	permSeen := map[int]bool{}
	for _, q := range perm {
		permSeen[q] = true
	}
	if len(permSeen) != 4 {
		t.Fatalf("hand must be a permutation, got %v", perm)
	}

	// SelectLightest honors backlog and deterministic tie-break.
	if got := apf.SelectLightest([]int{0, 2, 3}, []int{5, 0, 3, 9}); got != 2 {
		t.Fatalf("lightest = %d, want 2", got)
	}
	if got := apf.SelectLightest([]int{3, 1}, []int{0, 2, 2, 2}); got != 1 {
		t.Fatalf("tie-break = %d, want smallest index 1", got)
	}
}

// ---------------------------------------------------------------------------
// 3a) Single-tenant burst flood isolation via shuffle sharding
// ---------------------------------------------------------------------------

func TestAPFTaskSingleTenantFloodIsolation(t *testing.T) {
	const (
		queues = 12
		hand   = 4
		limit  = 20
		seats  = 8
		evilN  = 300
		goodN  = 24
	)
	cfg := apf.Config{
		Schemas: []apf.FlowSchema{
			{
				Name: "fs-evil", MatchingPrecedence: 10, PriorityLevel: "tenant",
				Rules:         []apf.PolicyRule{{Subjects: []apf.Subject{{Kind: apf.SubjectUser, Name: "evil-controller"}}}},
				Distinguisher: &apf.FlowDistinguisherMethod{Type: apf.DistinguisherByUser},
			},
			apfTaskCatchAllSchema(10000, "tenant"),
		},
		Levels: []apf.PriorityLevelConfig{{
			Name:         "tenant",
			Priority:     0,
			NominalSeats: seats,
			Queuing:      apfTaskQueues(queues, hand, limit, 42, time.Millisecond),
		}},
	}
	s := apfTaskScheduler(t, cfg)

	evilHand, err := s.HandFor("tenant", "evil-controller")
	if err != nil {
		t.Fatal(err)
	}

	// Pick a good tenant whose deterministic hand is disjoint from the evil
	// hand so queue-level isolation is observable exactly.
	goodUser := ""
	var goodHand []int
	for i := 0; i < 1000; i++ {
		name := fmt.Sprintf("good-tenant-%d", i)
		h, err := s.HandFor("tenant", name)
		if err != nil {
			t.Fatal(err)
		}
		if apfTaskDisjoint(h, evilHand) {
			goodUser, goodHand = name, h
			break
		}
	}
	if goodUser == "" {
		t.Fatal("could not find a disjoint good hand")
	}

	// Evil burst: everything is admitted until the hand shards saturate.
	var evilHandles []*apf.Handle
	evilAdmitted, evilRejected := 0, 0
	for i := 0; i < evilN; i++ {
		h, err := s.Admit(apf.Request{Username: "evil-controller", WorkEstimate: time.Millisecond})
		if err != nil {
			var ae *apf.AdmissionError
			if !errors.As(err, &ae) || !errors.Is(err, apf.ErrQueueFull) {
				t.Fatalf("evil request %d unexpected error: %v", i, err)
			}
			evilRejected++
			continue
		}
		evilAdmitted++
		evilHandles = append(evilHandles, h)
	}
	if evilAdmitted+evilRejected != evilN {
		t.Fatalf("accounting lost requests: admitted=%d rejected=%d total=%d", evilAdmitted, evilRejected, evilN)
	}
	if evilRejected == 0 {
		t.Fatal("flood must overflow the bounded hand queues")
	}
	// At burst time no virtual time advanced: at most `seats` are running and
	// at most hand*limit wait across the hand.
	if evilAdmitted > seats+hand*limit {
		t.Fatalf("evil admitted %d exceeds isolation bound %d", evilAdmitted, seats+hand*limit)
	}
	for _, h := range evilHandles {
		info := h.Info()
		if !apfTaskContains(evilHand, info.QueueIndex) {
			t.Fatalf("evil request landed on queue %d outside hand %v", info.QueueIndex, evilHand)
		}
	}

	// Good tenant arrives into disjoint shards while the flood is resident.
	var goodHandles []*apf.Handle
	for i := 0; i < goodN; i++ {
		h, err := s.Admit(apf.Request{Username: goodUser, WorkEstimate: 2 * time.Millisecond})
		if err != nil {
			t.Fatalf("good request %d must be admitted despite flood: %v", i, err)
		}
		goodHandles = append(goodHandles, h)
	}
	for _, h := range goodHandles {
		info := h.Info()
		if !apfTaskContains(goodHand, info.QueueIndex) {
			t.Fatalf("good request landed on queue %d outside good hand %v", info.QueueIndex, goodHand)
		}
		if apfTaskContains(evilHand, info.QueueIndex) {
			t.Fatalf("good request shared evil shard %d", info.QueueIndex)
		}
	}

	// Structural isolation at the queue layer: evil backlog lives only in its
	// hand and the good hand holds exactly the good burst.
	snap := s.Snapshot()
	var tenant *apf.LevelInfo
	for i := range snap.Levels {
		if snap.Levels[i].Name == "tenant" {
			tenant = &snap.Levels[i]
		}
	}
	if tenant == nil {
		t.Fatal("tenant level missing")
	}
	queueBacklog := map[int]int{}
	for _, q := range tenant.Queues {
		queueBacklog[q.Index] = q.Waiting
	}
	evilWaiting, goodWaiting := 0, 0
	for _, q := range evilHand {
		evilWaiting += queueBacklog[q]
	}
	for _, q := range goodHand {
		goodWaiting += queueBacklog[q]
	}
	if evilWaiting != hand*limit {
		t.Fatalf("evil hand waiting = %d, want saturated %d", evilWaiting, hand*limit)
	}
	if goodWaiting != goodN {
		t.Fatalf("good hand waiting = %d, want %d (disjoint isolation)", goodWaiting, goodN)
	}

	// Drain the virtual cluster. Every tenant request must finish; the good
	// tenant must not be starved by the flood.
	all := append(append([]*apf.Handle{}, evilHandles...), goodHandles...)
	infos := apfTaskDrain(t, s, all, time.Millisecond, 2000)
	apfTaskMustComplete(t, infos)

	var maxGoodWait time.Duration
	goodByID := map[uint64]bool{}
	for _, h := range goodHandles {
		goodByID[h.ID()] = true
	}
	for _, info := range infos {
		if goodByID[info.ID] && info.WaitDuration > maxGoodWait {
			maxGoodWait = info.WaitDuration
		}
	}
	if maxGoodWait > 100*time.Millisecond {
		t.Fatalf("good tenant max wait %s exceeds fairness bound 100ms (starvation?)", maxGoodWait)
	}
	st := s.Stats()
	if st.Completed != int64(evilAdmitted+goodN) {
		t.Fatalf("completed=%d want %d", st.Completed, evilAdmitted+goodN)
	}
	if st.EvictedTimeout != 0 {
		t.Fatalf("unexpected evictions: %d", st.EvictedTimeout)
	}
	if st.RejectedQueueFull != int64(evilRejected) {
		t.Fatalf("queue-full counter=%d want %d", st.RejectedQueueFull, evilRejected)
	}
	t.Logf("flood isolation: evil admitted=%d rejected=%d; good=%d maxWait=%s; evilHand=%v goodHand=%v",
		evilAdmitted, evilRejected, goodN, maxGoodWait, evilHand, goodHand)
}

// ---------------------------------------------------------------------------
// 3b) Multi-seat large query fairness with virtual-time SBFQ tags
// ---------------------------------------------------------------------------

func TestAPFTaskMultiSeatLargeQueryFairness(t *testing.T) {
	cfg := apf.Config{
		Schemas: []apf.FlowSchema{apfTaskCatchAllSchema(1, "fair")},
		Levels: []apf.PriorityLevelConfig{{
			Name:         "fair",
			Priority:     0,
			NominalSeats: 4,
			Queuing:      apfTaskQueues(8, 3, 100, 7, 10*time.Millisecond),
		}},
	}
	s := apfTaskScheduler(t, cfg)

	// Small requests are enqueued first so the large query cannot sit at the
	// head of a shard ahead of them.
	var smalls []*apf.Handle
	for i := 0; i < 8; i++ {
		h, err := s.Enqueue(apf.Request{Username: fmt.Sprintf("small-%d", i), WorkEstimate: 5 * time.Millisecond})
		if err != nil {
			t.Fatal(err)
		}
		smalls = append(smalls, h)
	}
	big, err := s.Enqueue(apf.Request{Username: "big-query", WorkEstimate: 40 * time.Millisecond})
	if err != nil {
		t.Fatal(err)
	}
	if info := big.Info(); info.Seats != 4 {
		t.Fatalf("big query width = %d seats, want 4 (40ms / 10ms quantum)", info.Seats)
	}

	started := s.Dispatch()
	if started != 4 {
		t.Fatalf("initial dispatch started %d requests, want 4 (all small, seats full)", started)
	}
	if big.Info().State != apf.StateWaiting {
		t.Fatalf("big query should wait behind fair tags, state=%s", big.Info().State)
	}
	runningSmall := 0
	for _, h := range smalls {
		if h.Info().State == apf.StateRunning {
			runningSmall++
		}
	}
	if runningSmall != 4 {
		t.Fatalf("running small requests = %d, want 4", runningSmall)
	}
	if li, _ := s.LevelInfo("fair"); li.SeatsInUse != 4 {
		t.Fatalf("seats in use = %d, want 4", li.SeatsInUse)
	}

	// t=5ms: first small wave finishes; second wave is dispatched.
	s.Advance(5 * time.Millisecond)
	completedWave1 := 0
	runningNow := 0
	for _, h := range smalls {
		switch h.Info().State {
		case apf.StateCompleted:
			completedWave1++
		case apf.StateRunning:
			runningNow++
		}
	}
	if completedWave1 != 4 || runningNow != 4 {
		t.Fatalf("after 5ms: completed wave1=%d running=%d, want 4/4", completedWave1, runningNow)
	}

	// t=10ms: second wave finishes; the 4-seat large query is dispatched.
	s.Advance(5 * time.Millisecond)
	bigInfo := big.Info()
	if bigInfo.State != apf.StateRunning {
		t.Fatalf("big query state at t=10ms = %s, want Running", bigInfo.State)
	}
	if bigInfo.StartedAt != 10*time.Millisecond {
		t.Fatalf("big started at %s, want 10ms", bigInfo.StartedAt)
	}
	if li, _ := s.LevelInfo("fair"); li.SeatsInUse != 4 {
		t.Fatalf("while big runs seats in use = %d, want exactly 4 (multi-seat width)", li.SeatsInUse)
	}

	// Let the big query finish and drain any remainder.
	all := append([]*apf.Handle{big}, smalls...)
	infos := apfTaskDrain(t, s, all, 5*time.Millisecond, 100)
	apfTaskMustComplete(t, infos)

	// Virtual-tag ordering: every small request was dispatched no later than
	// the second wave (t=5ms), strictly before the big query at t=10ms.
	dispatchAt := map[uint64]time.Duration{}
	for _, ev := range s.Events() {
		if ev.Kind == apf.EventDispatched {
			dispatchAt[ev.RequestID] = ev.At
		}
	}
	if dispatchAt[big.ID()] != 10*time.Millisecond {
		t.Fatalf("big dispatch event at %s, want 10ms", dispatchAt[big.ID()])
	}
	for i, h := range smalls {
		if dispatchAt[h.ID()] > 5*time.Millisecond {
			t.Fatalf("small-%d dispatched at %s after big fairness window", i, dispatchAt[h.ID()])
		}
	}
	t.Logf("multi-seat fairness: big width=4 started=10ms; 8 smalls dispatched by 5ms; all completed")
}

// ---------------------------------------------------------------------------
// Max queue wait eviction
// ---------------------------------------------------------------------------

func TestAPFTaskMaxQueueWaitEviction(t *testing.T) {
	cfg := apf.Config{
		Schemas: []apf.FlowSchema{apfTaskCatchAllSchema(1, "only")},
		Levels: []apf.PriorityLevelConfig{{
			Name:         "only",
			NominalSeats: 1,
			Queuing: apf.QueuingConfig{
				Queues: 4, HandSize: 2, QueueLengthLimit: 10,
				MaxQueueWait: 10 * time.Millisecond, ShardSeed: 3,
			},
		}},
	}
	s := apfTaskScheduler(t, cfg)

	hold, err := s.Admit(apf.Request{Username: "hold", WorkEstimate: time.Hour, Seats: 1})
	if err != nil {
		t.Fatal(err)
	}
	late, err := s.Admit(apf.Request{Username: "late", WorkEstimate: time.Millisecond})
	if err != nil {
		t.Fatal(err)
	}
	if hold.Info().State != apf.StateRunning || late.Info().State != apf.StateWaiting {
		t.Fatalf("precondition: hold=%s late=%s", hold.Info().State, late.Info().State)
	}

	s.Advance(10 * time.Millisecond)
	lateInfo := late.Info()
	if lateInfo.State != apf.StateEvicted || lateInfo.Reason != apf.ReasonTimeout {
		t.Fatalf("late request state=%s reason=%s, want Evicted/QueueTimeout", lateInfo.State, lateInfo.Reason)
	}
	if hold.Info().State != apf.StateRunning {
		t.Fatalf("long holder must still run, state=%s", hold.Info().State)
	}
	if li, _ := s.LevelInfo("only"); li.Waiting != 0 {
		t.Fatalf("evicted request must leave queue, waiting=%d", li.Waiting)
	}
	if st := s.Stats(); st.EvictedTimeout != 1 {
		t.Fatalf("evicted counter = %d, want 1", st.EvictedTimeout)
	}

	// The long holder eventually completes; evicted request stays terminal.
	s.Advance(time.Hour)
	if hold.Info().State != apf.StateCompleted {
		t.Fatalf("holder state=%s, want Completed", hold.Info().State)
	}
	if late.Info().State != apf.StateEvicted {
		t.Fatalf("evicted state must be stable, got %s", late.Info().State)
	}
}

// ---------------------------------------------------------------------------
// 3c) Borrowing caps (BorrowingLimitPercent / LendablePercent) and idle-only
// ---------------------------------------------------------------------------

func TestAPFTaskBorrowingLimitCap(t *testing.T) {
	cfg := apf.Config{
		Schemas: []apf.FlowSchema{
			{Name: "fs-b", MatchingPrecedence: 10, PriorityLevel: "borrower",
				Rules:         []apf.PolicyRule{{Subjects: []apf.Subject{{Kind: apf.SubjectUser, Name: "borrower-user"}}}},
				Distinguisher: &apf.FlowDistinguisherMethod{Type: apf.DistinguisherByUser}},
		},
		Levels: []apf.PriorityLevelConfig{
			{Name: "donor", Priority: 0, NominalSeats: 4, LendablePercent: 50,
				Queuing: apfTaskQueues(4, 2, 50, 1, time.Millisecond)},
			{Name: "borrower", Priority: 0, NominalSeats: 2, BorrowingLimitPercent: 50,
				Queuing: apfTaskQueues(4, 2, 50, 2, time.Millisecond)},
		},
	}
	s := apfTaskScheduler(t, cfg)

	var hs []*apf.Handle
	for i := 0; i < 6; i++ {
		h, err := s.Admit(apf.Request{Username: "borrower-user", WorkEstimate: 20 * time.Millisecond, Seats: 1})
		if err != nil {
			t.Fatal(err)
		}
		hs = append(hs, h)
	}
	infos := apfTaskDrain(t, s, hs, 5*time.Millisecond, 200)
	apfTaskMustComplete(t, infos)

	b, _ := s.LevelInfo("borrower")
	d, _ := s.LevelInfo("donor")
	if b.BorrowingCL != 1 {
		t.Fatalf("BorrowingCL = %d, want round(2*50/100)=1", b.BorrowingCL)
	}
	if b.PeakBorrowed > b.BorrowingCL {
		t.Fatalf("borrower peak borrowed=%d exceeds BorrowingCL=%d", b.PeakBorrowed, b.BorrowingCL)
	}
	if b.PeakSeatsInUse > b.NominalSeats+b.BorrowingCL {
		t.Fatalf("borrower peak seats=%d exceeds cap %d", b.PeakSeatsInUse, b.NominalSeats+b.BorrowingCL)
	}
	if d.LendableCL != 2 || d.PeakLent > d.LendableCL {
		t.Fatalf("donor LendableCL=%d peakLent=%d", d.LendableCL, d.PeakLent)
	}
	t.Logf("borrow cap: borrower peakSeats=%d peakBorrowed=%d (CL=%d); donor peakLent=%d (CL=%d)",
		b.PeakSeatsInUse, b.PeakBorrowed, b.BorrowingCL, d.PeakLent, d.LendableCL)
}

func TestAPFTaskLendableCapKeepsDonorBound(t *testing.T) {
	cfg := apf.Config{
		Schemas: []apf.FlowSchema{
			{Name: "fs-b", MatchingPrecedence: 10, PriorityLevel: "borrower",
				Rules:         []apf.PolicyRule{{Subjects: []apf.Subject{{Kind: apf.SubjectUser, Name: "borrower-user"}}}},
				Distinguisher: &apf.FlowDistinguisherMethod{Type: apf.DistinguisherByUser}},
		},
		Levels: []apf.PriorityLevelConfig{
			{Name: "donor", Priority: 0, NominalSeats: 4, LendablePercent: 50,
				Queuing: apfTaskQueues(4, 2, 50, 1, time.Millisecond)},
			{Name: "borrower", Priority: 0, NominalSeats: 2, BorrowingLimitPercent: 1000,
				Queuing: apfTaskQueues(4, 2, 50, 2, time.Millisecond)},
		},
	}
	s := apfTaskScheduler(t, cfg)

	var hs []*apf.Handle
	for i := 0; i < 6; i++ {
		h, err := s.Admit(apf.Request{Username: "borrower-user", WorkEstimate: time.Second, Seats: 1})
		if err != nil {
			t.Fatal(err)
		}
		hs = append(hs, h)
	}
	b, _ := s.LevelInfo("borrower")
	d, _ := s.LevelInfo("donor")
	if d.LentSeats != 2 {
		t.Fatalf("donor lent=%d immediately after burst, want LendableCL=2", d.LentSeats)
	}
	if b.BorrowedSeats != 2 || b.SeatsInUse != 4 {
		t.Fatalf("borrower borrowed=%d seatsInUse=%d, want 2/4 (2 own + 2 borrowed)", b.BorrowedSeats, b.SeatsInUse)
	}
	waiting := 0
	for _, h := range hs {
		if h.Info().State == apf.StateWaiting {
			waiting++
		}
	}
	if waiting != 2 {
		t.Fatalf("waiting requests=%d, want 2 after caps saturated", waiting)
	}

	infos := apfTaskDrain(t, s, hs, 100*time.Millisecond, 30)
	apfTaskMustComplete(t, infos)
	d2, _ := s.LevelInfo("donor")
	if d2.PeakLent > d2.LendableCL {
		t.Fatalf("donor peak lent=%d exceeds LendableCL=%d", d2.PeakLent, d2.LendableCL)
	}
}

func TestAPFTaskBorrowOnlyIdleSeats(t *testing.T) {
	cfg := apf.Config{
		Schemas: []apf.FlowSchema{
			{Name: "fs-d", MatchingPrecedence: 10, PriorityLevel: "donor",
				Rules:         []apf.PolicyRule{{Subjects: []apf.Subject{{Kind: apf.SubjectUser, Name: "donor-user"}}}},
				Distinguisher: &apf.FlowDistinguisherMethod{Type: apf.DistinguisherByUser}},
			{Name: "fs-b", MatchingPrecedence: 11, PriorityLevel: "borrower",
				Rules:         []apf.PolicyRule{{Subjects: []apf.Subject{{Kind: apf.SubjectUser, Name: "borrower-user"}}}},
				Distinguisher: &apf.FlowDistinguisherMethod{Type: apf.DistinguisherByUser}},
		},
		Levels: []apf.PriorityLevelConfig{
			{Name: "donor", Priority: 0, NominalSeats: 4, LendablePercent: 100,
				Queuing: apfTaskQueues(4, 2, 50, 1, time.Millisecond)},
			{Name: "borrower", Priority: 0, NominalSeats: 1, BorrowingLimitPercent: 200,
				Queuing: apfTaskQueues(4, 2, 50, 2, time.Millisecond)},
		},
	}
	s := apfTaskScheduler(t, cfg)

	var donorHs []*apf.Handle
	for i := 0; i < 3; i++ {
		h, err := s.Admit(apf.Request{Username: "donor-user", WorkEstimate: time.Second, Seats: 1})
		if err != nil {
			t.Fatal(err)
		}
		donorHs = append(donorHs, h)
	}
	b1, err := s.Admit(apf.Request{Username: "borrower-user", WorkEstimate: time.Second, Seats: 1})
	if err != nil {
		t.Fatal(err)
	}
	b2, err := s.Admit(apf.Request{Username: "borrower-user", WorkEstimate: time.Second, Seats: 1})
	if err != nil {
		t.Fatal(err)
	}
	b3, err := s.Admit(apf.Request{Username: "borrower-user", WorkEstimate: time.Second, Seats: 1})
	if err != nil {
		t.Fatal(err)
	}

	d, _ := s.LevelInfo("donor")
	if d.OwnSeatsUsed != 3 || d.LentSeats != 1 {
		t.Fatalf("donor ledger own=%d lent=%d, want 3/1 (only idle seat lent)", d.OwnSeatsUsed, d.LentSeats)
	}
	if b3.Info().State != apf.StateWaiting {
		t.Fatalf("third borrower must wait for donor idle seats, state=%s", b3.Info().State)
	}
	if b2.Info().State != apf.StateRunning || b1.Info().State != apf.StateRunning {
		t.Fatal("first two borrower requests should run")
	}

	all := append(append([]*apf.Handle{}, donorHs...), b1, b2, b3)
	infos := apfTaskDrain(t, s, all, 100*time.Millisecond, 30)
	apfTaskMustComplete(t, infos)
	if b3.Info().StartedAt < time.Second {
		t.Fatalf("b3 started at %s, expected after donor work freed seats (~1s)", b3.Info().StartedAt)
	}
}

// ---------------------------------------------------------------------------
// 3d) High-priority preemption reclaims borrowed leases; victim retries and
//     eventually completes (no starvation).
// ---------------------------------------------------------------------------

func TestAPFTaskHighPriorityPreemptionReclaimsBorrowedSeats(t *testing.T) {
	cfg := apf.Config{
		Schemas: []apf.FlowSchema{
			{Name: "fs-low", MatchingPrecedence: 10, PriorityLevel: "low",
				Rules:         []apf.PolicyRule{{Subjects: []apf.Subject{{Kind: apf.SubjectUser, Name: "low-user"}}}},
				Distinguisher: &apf.FlowDistinguisherMethod{Type: apf.DistinguisherByUser}},
			{Name: "fs-high", MatchingPrecedence: 11, PriorityLevel: "high",
				Rules:         []apf.PolicyRule{{Subjects: []apf.Subject{{Kind: apf.SubjectUser, Name: "high-user"}}}},
				Distinguisher: &apf.FlowDistinguisherMethod{Type: apf.DistinguisherByUser}},
		},
		Levels: []apf.PriorityLevelConfig{
			{Name: "pool", Priority: 1, NominalSeats: 4, LendablePercent: 50,
				Queuing: apfTaskQueues(4, 2, 50, 11, time.Millisecond)},
			{Name: "low", Priority: 10, NominalSeats: 2, BorrowingLimitPercent: 200,
				Queuing: apfTaskQueues(4, 2, 50, 22, time.Millisecond)},
			{Name: "high", Priority: 100, NominalSeats: 2, BorrowingLimitPercent: 100,
				Queuing: apfTaskQueues(4, 2, 50, 33, time.Millisecond)},
		},
	}
	s := apfTaskScheduler(t, cfg)

	// Phase A: four long low requests fill 2 own seats and 2 borrowed pool
	// seats, saturating the pool's LendableCL=2.
	var lowHs []*apf.Handle
	for i := 0; i < 4; i++ {
		h, err := s.Admit(apf.Request{
			Username: "low-user", WorkEstimate: time.Second, Seats: 1,
		})
		if err != nil {
			t.Fatal(err)
		}
		lowHs = append(lowHs, h)
	}
	pool, _ := s.LevelInfo("pool")
	low, _ := s.LevelInfo("low")
	if pool.LentSeats != 2 || low.BorrowedSeats != 2 || low.SeatsInUse != 4 {
		t.Fatalf("phase A ledger pool.lent=%d low.borrowed=%d low.seats=%d", pool.LentSeats, low.BorrowedSeats, low.SeatsInUse)
	}

	// Phase B: two long high requests occupy high's own nominal seats.
	var highLong []*apf.Handle
	for i := 0; i < 2; i++ {
		h, err := s.Admit(apf.Request{
			Username: "high-user", WorkEstimate: time.Second, Seats: 1,
		})
		if err != nil {
			t.Fatal(err)
		}
		highLong = append(highLong, h)
	}

	// Phase C: a short high request has no own seat and the pool's lend cap is
	// exhausted by low borrowers -> preemption must reclaim one borrowed lease.
	h3, err := s.Admit(apf.Request{
		Username: "high-user", WorkEstimate: 10 * time.Millisecond, Seats: 1,
	})
	if err != nil {
		t.Fatal(err)
	}
	if h3.Info().State != apf.StateRunning {
		t.Fatalf("high short request state=%s, want Running after preemption", h3.Info().State)
	}

	preemptEvents := []apf.Event{}
	for _, ev := range s.Events() {
		if ev.Kind == apf.EventPreempted {
			preemptEvents = append(preemptEvents, ev)
		}
	}
	if len(preemptEvents) != 1 {
		t.Fatalf("preemption events=%d, want exactly 1", len(preemptEvents))
	}
	victimID := preemptEvents[0].RequestID
	var victim *apf.Handle
	for _, h := range lowHs {
		if h.ID() == victimID {
			victim = h
		}
	}
	if victim == nil {
		t.Fatalf("preempted id %d is not one of the low requests", victimID)
	}
	if info := victim.Info(); info.State != apf.StateWaiting {
		t.Fatalf("victim after requeue state=%s, want Waiting", info.State)
	}
	pool, _ = s.LevelInfo("pool")
	if pool.LentSeats > pool.LendableCL {
		t.Fatalf("pool lent %d exceeds LendableCL %d after reclaim", pool.LentSeats, pool.LendableCL)
	}

	// t=10ms: short high finishes and releases the reclaimed lease; the
	// requeued low victim borrows it again and resumes.
	s.Advance(10 * time.Millisecond)
	if h3.Info().State != apf.StateCompleted {
		t.Fatalf("high short state=%s, want Completed", h3.Info().State)
	}
	if info := victim.Info(); info.State != apf.StateRunning || info.Attempts < 2 {
		t.Fatalf("victim should resume with retry, state=%s attempts=%d", info.State, info.Attempts)
	}

	// Advance past all long work; every request (including victim) completes.
	all := append(append(append([]*apf.Handle{}, lowHs...), highLong...), h3)
	infos := apfTaskDrain(t, s, all, 50*time.Millisecond, 60)
	apfTaskMustComplete(t, infos)
	if info := victim.Info(); info.Attempts < 2 {
		t.Fatalf("victim attempts=%d, want >=2 (preempted and retried)", info.Attempts)
	}
	if st := s.Stats(); st.Preemptions != 1 || st.Requeued != 1 {
		t.Fatalf("stats preemptions=%d requeued=%d, want 1/1", st.Preemptions, st.Requeued)
	}
	poolFinal, _ := s.LevelInfo("pool")
	if poolFinal.PeakLent > poolFinal.LendableCL {
		t.Fatalf("pool peak lent %d exceeded cap %d", poolFinal.PeakLent, poolFinal.LendableCL)
	}
	t.Logf("preemption: victim %d reclaimed at t=0, retried at t=10ms, all %d requests completed without starvation",
		victimID, len(all))
}

// ---------------------------------------------------------------------------
// Concurrency sanity under the race detector
// ---------------------------------------------------------------------------

func TestAPFTaskSchedulerConcurrent(t *testing.T) {
	s := apfTaskScheduler(t, apf.Config{
		Schemas: []apf.FlowSchema{apfTaskCatchAllSchema(1, "shared")},
		Levels: []apf.PriorityLevelConfig{{
			Name: "shared", NominalSeats: 16,
			Queuing: apfTaskQueues(8, 3, 200, 99, time.Millisecond),
		}},
	})

	var producers sync.WaitGroup
	var mu sync.Mutex
	var handles []*apf.Handle
	for g := 0; g < 8; g++ {
		producers.Add(1)
		go func(g int) {
			defer producers.Done()
			for i := 0; i < 25; i++ {
				h, err := s.Admit(apf.Request{
					Username: fmt.Sprintf("user-%d-%d", g, i), WorkEstimate: time.Millisecond,
				})
				if err != nil {
					t.Errorf("concurrent admit: %v", err)
					return
				}
				mu.Lock()
				handles = append(handles, h)
				mu.Unlock()
			}
		}(g)
	}

	stop := make(chan struct{})
	go func() {
		for {
			select {
			case <-stop:
				return
			default:
				s.Advance(time.Millisecond)
			}
		}
	}()

	producers.Wait()
	close(stop)

	mu.Lock()
	hs := append([]*apf.Handle{}, handles...)
	mu.Unlock()
	infos := apfTaskDrain(t, s, hs, time.Millisecond, 2000)
	apfTaskMustComplete(t, infos)
}

// TestAPFTaskSharesHelperAndTerminologyAliases checks the APF share-to-seat
// formula and the upstream-style type aliases.
func TestAPFTaskSharesHelperAndTerminologyAliases(t *testing.T) {
	// 30/170 shares of 600 seats -> ceil(30/170*600) = ceil(105.88) = 106.
	if got := apf.NominalSeatsFromShares(30, 170, 600); got != 106 {
		t.Fatalf("NominalSeatsFromShares(30,170,600)=%d, want 106", got)
	}
	if got := apf.NominalSeatsFromShares(40, 100, 600); got != 240 {
		t.Fatalf("NominalSeatsFromShares(40,100,600)=%d, want 240", got)
	}
	var plc apf.PriorityLevelConfiguration = apf.PriorityLevelConfig{Name: "x", NominalSeats: 3}
	var qc apf.QueuingConfiguration = apf.QueuingConfig{Queues: 2}
	if plc.Name != "x" || plc.NominalSeats != 3 || qc.Queues != 2 {
		t.Fatal("terminology aliases must be usable as the canonical types")
	}
}

// TestAPFTaskManualCompletionSinkAndQuiescence exercises the gateway-facing
// manual completion path, the event sink and the RunUntilQuiescent helper.
func TestAPFTaskManualCompletionSinkAndQuiescence(t *testing.T) {
	var sinkKinds []apf.EventKind
	s := apfTaskScheduler(t, apf.Config{
		Schemas:          []apf.FlowSchema{apfTaskCatchAllSchema(1, "lv")},
		Levels:           []apf.PriorityLevelConfig{{Name: "lv", NominalSeats: 2}},
		ManualCompletion: true,
		EventSink: func(ev apf.Event) {
			sinkKinds = append(sinkKinds, ev.Kind)
		},
	})
	h, err := s.Admit(apf.Request{Username: "manual", WorkEstimate: time.Hour, Seats: 1})
	if err != nil {
		t.Fatal(err)
	}
	if h.Info().State != apf.StateRunning {
		t.Fatalf("request should dispatch even in manual mode, state=%s", h.Info().State)
	}
	// Advancing must not auto-complete in manual mode.
	s.Advance(time.Minute)
	if h.Info().State != apf.StateRunning {
		t.Fatalf("manual mode must not auto-complete, state=%s", h.Info().State)
	}
	if err := s.Complete(h.ID()); err != nil {
		t.Fatal(err)
	}
	if h.Info().State != apf.StateCompleted {
		t.Fatalf("after Complete state=%s", h.Info().State)
	}
	foundAdmitted, foundCompleted := false, false
	for _, k := range sinkKinds {
		if k == apf.EventAdmitted {
			foundAdmitted = true
		}
		if k == apf.EventCompleted {
			foundCompleted = true
		}
	}
	if !foundAdmitted || !foundCompleted {
		t.Fatalf("event sink missing events: %v", sinkKinds)
	}

	// RunUntilQuiescent drains an automatic scheduler.
	auto := apfTaskScheduler(t, apf.Config{
		Schemas: []apf.FlowSchema{apfTaskCatchAllSchema(1, "lv2")},
		Levels:  []apf.PriorityLevelConfig{{Name: "lv2", NominalSeats: 3}},
	})
	var hs []*apf.Handle
	for i := 0; i < 5; i++ {
		hh, err := auto.Admit(apf.Request{Username: fmt.Sprintf("q-%d", i), WorkEstimate: 7 * time.Millisecond})
		if err != nil {
			t.Fatal(err)
		}
		hs = append(hs, hh)
	}
	auto.RunUntilQuiescent(time.Millisecond, 500*time.Millisecond)
	for _, hh := range hs {
		if hh.Info().State != apf.StateCompleted {
			t.Fatalf("quiescent drain left request %d in %s", hh.ID(), hh.Info().State)
		}
	}
}
