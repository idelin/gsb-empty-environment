package igmpv3

import (
	"slices"
	"testing"
	"time"
)

var (
	testGroup = MustParseSource("239.1.1.1")
	src1      = MustParseSource("192.0.2.1")
	src2      = MustParseSource("192.0.2.2")
	src3      = MustParseSource("192.0.2.3")
	src4      = MustParseSource("192.0.2.4")
	src5      = MustParseSource("192.0.2.5")
)

func testConfig() Config {
	cfg := DefaultConfig()
	cfg.QueryInterval = 100 * time.Second
	cfg.QueryResponseInterval = 10 * time.Second
	cfg.GroupMembershipInterval = 100 * time.Second
	cfg.LastMemberQueryInterval = time.Second
	cfg.LastMemberQueryCount = 2
	cfg.LastMemberQueryTime = 2 * time.Second
	cfg.StartupQueryInterval = 25 * time.Second
	cfg.StartupQueryCount = 2
	cfg.OtherQuerierPresentTimeout = 10 * time.Second
	cfg.OlderVersionQuerierPresentTimeout = 20 * time.Second
	cfg.OlderVersionHostPresentTimeout = 20 * time.Second
	return cfg
}

func mustState(t *testing.T, r *Router, group Group) GroupState {
	t.Helper()
	state, ok := r.GroupState(group)
	if !ok {
		t.Fatalf("group %s has no state", group)
	}
	return state
}

func wantSources(t *testing.T, label string, got, want []Source) {
	t.Helper()
	if !slices.Equal(got, want) {
		t.Fatalf("%s = %v, want %v", label, got, want)
	}
}

func wantDuration(t *testing.T, label string, got, want time.Duration) {
	t.Helper()
	if got != want {
		t.Fatalf("%s = %v, want %v", label, got, want)
	}
}

func querySources(q Query) []Source { return uniqueSources(q.Sources) }

func excludeXY(t *testing.T) (*Router, Group) {
	t.Helper()
	r := NewRouter(testConfig())
	r.ProcessRecord(testGroup, NewRecord(RecordModeIsExclude, src5))
	r.ProcessRecord(testGroup, NewRecord(RecordModeIsInclude, src1, src2))
	state := mustState(t, r, testGroup)
	wantSources(t, "X", state.X, []Source{src1, src2})
	wantSources(t, "Y", state.Y, []Source{src5})
	return r, testGroup
}

func TestIncludeModeRecordTransitions(t *testing.T) {
	r := NewRouter(testConfig())
	g := testGroup

	if out := r.ProcessRecord(g, NewRecord(RecordModeIsInclude, src1)); len(out) != 0 {
		t.Fatalf("IS_IN emitted %d queries", len(out))
	}
	state := mustState(t, r, g)
	if state.FilterMode != FilterModeInclude {
		t.Fatalf("mode = %s", state.FilterMode)
	}
	wantSources(t, "INCLUDE A", state.X, []Source{src1})

	r.ProcessRecord(g, NewRecord(RecordModeIsInclude, src1, src2))
	r.ProcessRecord(g, NewRecord(RecordAllowNewSources, src3))
	state = mustState(t, r, g)
	wantSources(t, "after IS_IN + ALLOW", state.X, []Source{src1, src2, src3})

	out := r.ProcessRecord(g, NewRecord(RecordBlockOldSources, src2, src4))
	if len(out) != 1 || out[0].Kind != QueryGroupAndSourceSpecific {
		t.Fatalf("BLOCK query = %+v", out)
	}
	wantSources(t, "BLOCK query sources", querySources(out[0]), []Source{src2})
	if out[0].Suppress {
		t.Fatal("first BLOCK query must have S=0")
	}
	timer, _ := mustState(t, r, g).SourceTimer(src2)
	wantDuration(t, "BLOCK queried source timer", timer, 2*time.Second)

	out = r.ProcessRecord(g, NewRecord(RecordChangeToIncludeMode, src1, src4))
	if len(out) != 1 {
		t.Fatalf("TO_IN emitted %d queries, want 1", len(out))
	}
	wantSources(t, "TO_IN old-only query", querySources(out[0]), []Source{src2, src3})
	state = mustState(t, r, g)
	wantSources(t, "TO_IN union", state.X, []Source{src1, src2, src3, src4})

	out = r.ProcessRecord(g, NewRecord(RecordChangeToExcludeMode, src2, src5))
	if len(out) != 1 {
		t.Fatalf("TO_EX emitted %d queries, want 1", len(out))
	}
	wantSources(t, "TO_EX queried X intersection", querySources(out[0]), []Source{src2})
	state = mustState(t, r, g)
	if state.FilterMode != FilterModeExclude {
		t.Fatalf("mode after TO_EX = %s", state.FilterMode)
	}
	wantSources(t, "TO_EX X", state.X, []Source{src2})
	wantSources(t, "TO_EX Y", state.Y, []Source{src5})
	wantDuration(t, "TO_EX group timer", state.GroupTimer, 100*time.Second)
}

func TestIncludeToExcludeCurrentStateDoesNotQuery(t *testing.T) {
	r := NewRouter(testConfig())
	g := testGroup
	r.ProcessRecord(g, NewRecord(RecordModeIsInclude, src1, src2))
	r.Advance(10 * time.Second)
	out := r.ProcessRecord(g, NewRecord(RecordModeIsExclude, src2, src3))
	if len(out) != 0 {
		t.Fatalf("IS_EX emitted %d queries, want 0", len(out))
	}
	state := mustState(t, r, g)
	if state.FilterMode != FilterModeExclude {
		t.Fatalf("mode = %s", state.FilterMode)
	}
	wantSources(t, "IS_EX X", state.X, []Source{src2})
	wantSources(t, "IS_EX Y", state.Y, []Source{src3})
	// src1 was deleted; src2 retained its old timer.
	if _, ok := state.SourceTimer(src1); ok {
		t.Fatal("A-B source survived IS_EX")
	}
	timer, _ := state.SourceTimer(src2)
	wantDuration(t, "retained X timer", timer, 90*time.Second)
	wantDuration(t, "IS_EX group timer", state.GroupTimer, 100*time.Second)
}

func TestExcludeModeRecordTransitions(t *testing.T) {
	t.Run("IS_IN", func(t *testing.T) {
		r, g := excludeXY(t)
		out := r.ProcessRecord(g, NewRecord(RecordModeIsInclude, src1, src3, src5))
		if len(out) != 0 {
			t.Fatalf("IS_IN emitted %d queries", len(out))
		}
		state := mustState(t, r, g)
		wantSources(t, "X", state.X, []Source{src1, src2, src3, src5})
		wantSources(t, "Y", state.Y, nil)
		wantDuration(t, "group timer", state.GroupTimer, 100*time.Second)
		timer, _ := state.SourceTimer(src3)
		wantDuration(t, "new X timer", timer, 100*time.Second)
	})

	t.Run("IS_EX", func(t *testing.T) {
		r, g := excludeXY(t)
		out := r.ProcessRecord(g, NewRecord(RecordModeIsExclude, src1, src4, src5))
		if len(out) != 0 {
			t.Fatalf("IS_EX emitted %d queries", len(out))
		}
		state := mustState(t, r, g)
		wantSources(t, "X", state.X, []Source{src1, src4})
		wantSources(t, "Y", state.Y, []Source{src5})
		if _, ok := state.SourceTimer(src2); ok {
			t.Fatal("X-A source was not deleted")
		}
		timer, _ := state.SourceTimer(src4)
		wantDuration(t, "new source timer", timer, 100*time.Second)
		wantDuration(t, "group timer", state.GroupTimer, 100*time.Second)
	})

	t.Run("TO_IN", func(t *testing.T) {
		r, g := excludeXY(t)
		out := r.ProcessRecord(g, NewRecord(RecordChangeToIncludeMode, src1, src4, src5))
		if len(out) != 2 {
			t.Fatalf("TO_IN emitted %d queries, want source + group", len(out))
		}
		if out[0].Kind != QueryGroupAndSourceSpecific || out[1].Kind != QueryGroupSpecific {
			t.Fatalf("TO_IN query kinds = %s, %s", out[0].Kind, out[1].Kind)
		}
		wantSources(t, "X-A query", querySources(out[0]), []Source{src2})
		wantDuration(t, "group timer lowered by Q(G)", mustState(t, r, g).GroupTimer, 2*time.Second)
		state := mustState(t, r, g)
		wantSources(t, "X", state.X, []Source{src1, src2, src4, src5})
		wantSources(t, "Y", state.Y, nil)
		timer, _ := state.SourceTimer(src2)
		wantDuration(t, "X-A timer", timer, 2*time.Second)
	})

	t.Run("TO_EX", func(t *testing.T) {
		r, g := excludeXY(t)
		out := r.ProcessRecord(g, NewRecord(RecordChangeToExcludeMode, src1, src4, src5))
		if len(out) != 1 {
			t.Fatalf("TO_EX emitted %d queries, want 1", len(out))
		}
		wantSources(t, "A-Y query", querySources(out[0]), []Source{src1, src4})
		state := mustState(t, r, g)
		wantSources(t, "X", state.X, []Source{src1, src4})
		wantSources(t, "Y", state.Y, []Source{src5})
		if _, ok := state.SourceTimer(src2); ok {
			t.Fatal("X-A source was not deleted")
		}
		for _, src := range []Source{src1, src4} {
			timer, _ := state.SourceTimer(src)
			wantDuration(t, "queried source timer", timer, 2*time.Second)
		}
		wantDuration(t, "group timer reset", state.GroupTimer, 100*time.Second)
	})

	t.Run("ALLOW", func(t *testing.T) {
		r, g := excludeXY(t)
		out := r.ProcessRecord(g, NewRecord(RecordAllowNewSources, src1, src4, src5))
		if len(out) != 0 {
			t.Fatalf("ALLOW emitted %d queries", len(out))
		}
		state := mustState(t, r, g)
		wantSources(t, "X", state.X, []Source{src1, src2, src4, src5})
		wantSources(t, "Y", state.Y, nil)
		timer, _ := state.SourceTimer(src4)
		wantDuration(t, "new source timer", timer, 100*time.Second)
	})

	t.Run("BLOCK", func(t *testing.T) {
		r, g := excludeXY(t)
		out := r.ProcessRecord(g, NewRecord(RecordBlockOldSources, src1, src4, src5))
		if len(out) != 1 {
			t.Fatalf("BLOCK emitted %d queries, want 1", len(out))
		}
		wantSources(t, "A-Y query", querySources(out[0]), []Source{src1, src4})
		state := mustState(t, r, g)
		wantSources(t, "X", state.X, []Source{src1, src2, src4})
		wantSources(t, "Y", state.Y, []Source{src5})
		// The newly blocked src4 (A-X-Y) is inserted with the group timer
		// and then lowered to LMQT by the query operation.
		timer, _ := state.SourceTimer(src4)
		wantDuration(t, "newly blocked timer", timer, 2*time.Second)
		timer, _ = state.SourceTimer(src1)
		wantDuration(t, "existing X query timer", timer, 2*time.Second)
		timer, _ = state.SourceTimer(src2)
		wantDuration(t, "non-reported X timer", timer, 100*time.Second)
		wantDuration(t, "group timer unchanged", state.GroupTimer, 100*time.Second)
		// A source already in Y is not moved out of Y by BLOCK.
		if !state.Sources[0].Excluded && len(state.Y) == 0 {
			t.Fatal("Y set unexpectedly empty")
		}
	})
}

func TestGroupTimerExpiry(t *testing.T) {
	t.Run("X nonempty switches to INCLUDE(X)", func(t *testing.T) {
		r := NewRouter(testConfig())
		g := testGroup
		r.ProcessRecord(g, NewRecord(RecordModeIsExclude, src5))
		r.Advance(40 * time.Second)
		r.ProcessRecord(g, NewRecord(RecordModeIsInclude, src1))
		state := mustState(t, r, g)
		wantDuration(t, "group timer before expiry", state.GroupTimer, 60*time.Second)
		wantDuration(t, "source timer before expiry", state.Sources[0].Timer, 100*time.Second)

		out := r.Advance(60 * time.Second)
		if len(out) != 0 {
			t.Fatalf("group expiry emitted %d queries", len(out))
		}
		state = mustState(t, r, g)
		if state.FilterMode != FilterModeInclude {
			t.Fatalf("mode = %s, want INCLUDE", state.FilterMode)
		}
		wantSources(t, "INCLUDE(X)", state.X, []Source{src1})
		wantSources(t, "Y removed", state.Y, nil)
		wantDuration(t, "INCLUDE group timer", state.GroupTimer, 0)
		wantDuration(t, "remaining source timer", state.SourceTimerValue(t, src1), 40*time.Second)
		if !r.ShouldForward(src1, g) {
			t.Fatal("X source must be forwarded after transition")
		}
		if r.ShouldForward(src5, g) {
			t.Fatal("former Y source must not be forwarded in INCLUDE mode")
		}
	})

	t.Run("X empty deletes group", func(t *testing.T) {
		r := NewRouter(testConfig())
		g := testGroup
		r.ProcessRecord(g, NewRecord(RecordModeIsExclude))
		if !r.HasGroup(g) {
			t.Fatal("EXCLUDE empty group was not created")
		}
		r.Advance(100 * time.Second)
		if r.HasGroup(g) {
			t.Fatal("group survived group-timer expiry with empty X")
		}
	})
}

func (s GroupState) SourceTimerValue(t *testing.T, src Source) time.Duration {
	t.Helper()
	timer, ok := s.SourceTimer(src)
	if !ok {
		t.Fatalf("source %s missing", src)
	}
	return timer
}

func TestSourceTimerExpiryMovesToY(t *testing.T) {
	r, g := excludeXY(t)
	out := r.ProcessRecord(g, NewRecord(RecordChangeToExcludeMode, src4))
	if len(out) != 1 {
		t.Fatalf("TO_EX emitted %d queries", len(out))
	}
	state := mustState(t, r, g)
	wantSources(t, "new X", state.X, []Source{src4})
	wantSources(t, "old Y", state.Y, nil)

	r.Advance(2 * time.Second)
	state = mustState(t, r, g)
	if state.FilterMode != FilterModeExclude {
		t.Fatalf("mode = %s", state.FilterMode)
	}
	wantSources(t, "X after source expiry", state.X, nil)
	wantSources(t, "Y after source expiry", state.Y, []Source{src4})
}

func TestInboundSuppressionFlag(t *testing.T) {
	t.Run("group query", func(t *testing.T) {
		r, g := excludeXY(t)
		r.ReceiveQuery(Query{Group: g, Suppress: false})
		wantDuration(t, "S=0 group timer", mustState(t, r, g).GroupTimer, 2*time.Second)

		r, g = excludeXY(t)
		r.ReceiveQuery(Query{Group: g, Suppress: true})
		wantDuration(t, "S=1 group timer", mustState(t, r, g).GroupTimer, 100*time.Second)
	})

	t.Run("group and source query", func(t *testing.T) {
		r, g := excludeXY(t)
		r.ReceiveQuery(Query{Group: g, Sources: []Source{src1}, Suppress: false})
		state := mustState(t, r, g)
		timer, _ := state.SourceTimer(src1)
		wantDuration(t, "S=0 source timer", timer, 2*time.Second)
		timer, _ = state.SourceTimer(src2)
		wantDuration(t, "unmentioned source timer", timer, 100*time.Second)
		wantDuration(t, "group timer untouched", state.GroupTimer, 100*time.Second)

		r, g = excludeXY(t)
		r.ReceiveQuery(Query{Group: g, Sources: []Source{src1}, Suppress: true})
		state = mustState(t, r, g)
		timer, _ = state.SourceTimer(src1)
		wantDuration(t, "S=1 source timer", timer, 100*time.Second)
	})
}

func TestQueryRetransmissionsAndOutboundSFlag(t *testing.T) {
	cfg := testConfig()
	cfg.RobustnessVariable = 3
	cfg.LastMemberQueryCount = 3
	cfg.LastMemberQueryTime = 3 * time.Second

	t.Run("robustness count", func(t *testing.T) {
		r := NewRouter(cfg)
		g := testGroup
		r.ProcessRecord(g, NewRecord(RecordModeIsInclude, src1))
		out := r.ProcessRecord(g, NewRecord(RecordBlockOldSources, src1))
		if len(out) != 1 || out[0].Suppress {
			t.Fatalf("immediate query = %+v", out)
		}
		total := len(out)
		for i := 1; i < cfg.LastMemberQueryCount; i++ {
			q := r.Advance(cfg.LastMemberQueryInterval)
			total += len(q)
			if len(q) != 1 {
				t.Fatalf("retransmission %d emitted %d queries", i, len(q))
			}
			if q[0].Retransmission != i || q[0].Suppress {
				t.Fatalf("retransmission query = %+v", q[0])
			}
		}
		if total != cfg.LastMemberQueryCount {
			t.Fatalf("total queries = %d, want %d", total, cfg.LastMemberQueryCount)
		}
	})

	t.Run("S set after source timer refresh", func(t *testing.T) {
		r := NewRouter(cfg)
		g := testGroup
		r.ProcessRecord(g, NewRecord(RecordModeIsInclude, src1))
		r.ProcessRecord(g, NewRecord(RecordBlockOldSources, src1))
		r.Advance(500 * time.Millisecond)
		r.ProcessRecord(g, NewRecord(RecordModeIsInclude, src1))
		out := r.Advance(500 * time.Millisecond)
		if len(out) != 1 {
			t.Fatalf("retransmission emitted %d queries", len(out))
		}
		if !out[0].Suppress {
			t.Fatal("retransmission with refreshed source timer must set S=1")
		}
		wantSources(t, "S=1 query sources", querySources(out[0]), []Source{src1})
	})

	t.Run("group retransmission S set after group timer refresh", func(t *testing.T) {
		r, g := excludeXY(t)
		out := r.ProcessRecord(g, NewRecord(RecordChangeToIncludeMode, src4))
		if len(out) != 2 {
			t.Fatalf("TO_IN emitted %d queries", len(out))
		}
		r.Advance(500 * time.Millisecond)
		r.ProcessRecord(g, NewRecord(RecordModeIsExclude, src5))
		out = r.Advance(500 * time.Millisecond)
		if len(out) != 1 || out[0].Kind != QueryGroupSpecific {
			t.Fatalf("group retransmission = %+v", out)
		}
		if !out[0].Suppress {
			t.Fatal("group query with refreshed group timer must set S=1")
		}
	})
}

func TestQuerierElectionAndTakeover(t *testing.T) {
	cfg := testConfig()
	cfg.RouterAddress = MustParseSource("192.0.2.10")
	r := NewRouter(cfg)
	higher := MustParseSource("192.0.2.20")
	lower := MustParseSource("192.0.2.5")

	r.ReceiveQuery(Query{Version: IGMPv3, Querier: higher})
	if !r.IsQuerier() {
		t.Fatal("higher-IP querier must not displace a lower local address")
	}

	r.ReceiveQuery(Query{Version: IGMPv3, Querier: lower})
	if r.IsQuerier() {
		t.Fatal("lower-IP querier must win")
	}
	if got := r.Querier(); got != lower {
		t.Fatalf("querier = %s, want %s", got, lower)
	}
	timer, other := r.OtherQuerierPresent()
	wantDuration(t, "other-querier timer", timer, 10*time.Second)
	if other != lower {
		t.Fatalf("other querier = %s", other)
	}

	if out := r.Advance(9 * time.Second); len(out) != 0 {
		t.Fatalf("pre-takeover advance emitted %d queries", len(out))
	}
	if r.IsQuerier() {
		t.Fatal("took over before other-querier timer expired")
	}

	out := r.Advance(time.Second)
	if !r.IsQuerier() {
		t.Fatal("did not take over after other-querier timer expired")
	}
	if len(out) == 0 || out[0].Kind != QueryGeneral {
		t.Fatalf("takeover output = %+v", out)
	}
	if out[0].Querier != cfg.RouterAddress {
		t.Fatalf("takeover query source = %s", out[0].Querier)
	}
	wantDuration(t, "takeover time", out[0].Time.Sub(time.Unix(0, 0).UTC()), 10*time.Second)
}

func TestOlderVersionCompatibility(t *testing.T) {
	t.Run("v2 report downgrade and restore", func(t *testing.T) {
		r := NewRouter(testConfig())
		g := testGroup
		r.ProcessRecord(g, NewRecord(RecordModeIsInclude, src1, src2))
		r.ProcessV2Report(g)

		state := mustState(t, r, g)
		if state.FilterMode != FilterModeExclude {
			t.Fatalf("compat mode filter = %s", state.FilterMode)
		}
		wantSources(t, "compat source list", state.X, nil)
		wantSources(t, "compat excluded list", state.Y, nil)
		if state.Compatibility != CompatIGMPv2 {
			t.Fatalf("compatibility = %s", state.Compatibility)
		}
		wantDuration(t, "older host timer", state.OlderVersionHostTimer, 20*time.Second)
		for _, src := range []Source{src1, src2, src3} {
			if !r.ShouldForward(src, g) {
				t.Fatalf("source %s must be forwarded in v2 compatibility mode", src)
			}
		}

		// v3 source filtering is ignored while the older host is present.
		if out := r.ProcessRecord(g, NewRecord(RecordModeIsInclude, src1)); len(out) != 0 {
			t.Fatalf("v3 report during compat emitted %d queries", len(out))
		}
		state = mustState(t, r, g)
		wantSources(t, "ignored v3 source", state.X, nil)

		r.Advance(20 * time.Second)
		if got := r.GroupCompatibility(g); got != CompatIGMPv3 {
			t.Fatalf("compatibility after timeout = %s", got)
		}
		// Source filtering is accepted again.
		r.ProcessRecord(g, NewRecord(RecordModeIsInclude, src1))
		state = mustState(t, r, g)
		wantSources(t, "resumed X", state.X, []Source{src1})

		// The group is still EXCLUDE until its group timer expires.
		r.Advance(80 * time.Second)
		state = mustState(t, r, g)
		if state.FilterMode != FilterModeInclude {
			t.Fatalf("mode after group timer = %s", state.FilterMode)
		}
		wantSources(t, "restored INCLUDE(X)", state.X, []Source{src1})
		if r.ShouldForward(src2, g) {
			t.Fatal("restored INCLUDE state must prune unrequested src2")
		}
	})

	t.Run("v1 outlasts v2 and then restores", func(t *testing.T) {
		r := NewRouter(testConfig())
		g := testGroup
		r.ProcessV1Report(g)
		r.Advance(10 * time.Second)
		r.ProcessV2Report(g)
		if got := r.GroupCompatibility(g); got != CompatIGMPv1 {
			t.Fatalf("compatibility = %s, want IGMPv1", got)
		}
		r.Advance(10 * time.Second)
		if got := r.GroupCompatibility(g); got != CompatIGMPv2 {
			t.Fatalf("compatibility after v1 expiry = %s, want IGMPv2", got)
		}
		r.Advance(10 * time.Second)
		if got := r.GroupCompatibility(g); got != CompatIGMPv3 {
			t.Fatalf("compatibility after v2 expiry = %s, want IGMPv3", got)
		}
	})

	t.Run("older querier interface compatibility", func(t *testing.T) {
		cfg := testConfig()
		cfg.RouterAddress = MustParseSource("192.0.2.10")
		r := NewRouter(cfg)
		r.ReceiveQuery(Query{Version: IGMPv2, Querier: MustParseSource("192.0.2.20")})
		if got := r.InterfaceCompatibility(); got != CompatIGMPv2 {
			t.Fatalf("interface compatibility = %s", got)
		}
		r.Advance(20 * time.Second)
		if got := r.InterfaceCompatibility(); got != CompatIGMPv3 {
			t.Fatalf("interface compatibility after timeout = %s", got)
		}
	})
}

func TestForwardingDecisions(t *testing.T) {
	r := NewRouter(testConfig())
	g := testGroup
	if r.ShouldForward(src1, g) || r.ShouldForwardGroup(g) {
		t.Fatal("missing group must be pruned")
	}

	r.ProcessRecord(g, NewRecord(RecordModeIsInclude, src1))
	if !r.ShouldForward(src1, g) || r.ShouldForward(src2, g) {
		t.Fatal("INCLUDE forwarding decision is wrong")
	}
	if !r.ShouldForwardGroup(g) {
		t.Fatal("active INCLUDE group must have (*,G) forwarding")
	}
	r.ProcessRecord(g, NewRecord(RecordAllowNewSources, src2))
	if !r.ShouldForward(src2, g) {
		t.Fatal("ALLOW source not forwarded")
	}

	r.Advance(100 * time.Second)
	if r.HasGroup(g) || r.ShouldForward(src1, g) || r.ShouldForwardGroup(g) {
		t.Fatal("INCLUDE group did not expire after source timers")
	}

	r2 := NewRouter(testConfig())
	r2.ProcessRecord(g, NewRecord(RecordModeIsExclude, src3))
	if !r2.ShouldForward(src1, g) || !r2.ShouldForward(src2, g) {
		t.Fatal("EXCLUDE must forward sources outside Y")
	}
	if r2.ShouldForward(src3, g) {
		t.Fatal("EXCLUDE must prune Y source")
	}
	if !r2.ShouldForwardGroup(g) {
		t.Fatal("EXCLUDE group must forward (*,G)")
	}
}

func TestMaxResponseCodeRoundTrip(t *testing.T) {
	for _, d := range []time.Duration{
		0,
		100 * time.Millisecond,
		time.Second,
		10 * time.Second,
		30 * time.Second,
	} {
		code := EncodeMaxResponseCode(d)
		got := DecodeMaxResponseCode(code)
		if got < d {
			t.Fatalf("encode %v -> code %d decodes to %v", d, code, got)
		}
	}
}

func TestConfigDerivedTimers(t *testing.T) {
	cfg := DefaultConfig()
	cfg.RobustnessVariable = 3
	cfg.QueryInterval = 10 * time.Second
	cfg.QueryResponseInterval = 2 * time.Second
	got := cfg.normalized()
	wantDuration(t, "GMI", got.GroupMembershipInterval, 32*time.Second)
	wantDuration(t, "LMQT", got.LastMemberQueryTime, 3*time.Second)
	if got.LastMemberQueryCount != 3 {
		t.Fatalf("LMQC = %d, want 3", got.LastMemberQueryCount)
	}
	wantDuration(t, "OQPT", got.OtherQuerierPresentTimeout, 32*time.Second)
	wantDuration(t, "older host", got.OlderVersionHostPresentTimeout, 32*time.Second)
	wantDuration(t, "startup QI", got.StartupQueryInterval, 2500*time.Millisecond)
}
