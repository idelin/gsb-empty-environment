package flowspec

import "testing"

func TestDiscardRule(t *testing.T) {
	rule := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
	).WithID("deny").WithActions(TrafficRateEC(0))

	eng := Compile([]*Rule{rule}, nil)
	d := eng.Classify(Packet{DstAddr: mustAddr("10.0.0.1")})
	if d.Verdict != VerdictDiscard {
		t.Fatalf("verdict = %v, want discard", d.Verdict)
	}
}

func TestNonTerminalRulesChainActions(t *testing.T) {
	// Higher priority rule marks DSCP but is non-terminal; lower priority then
	// rate-limits and redirects. Both must contribute to one decision.
	mark := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
	).WithID("mark").WithActions(TrafficMarkingEC(46)) // Terminal bit clear

	limit := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
		ScalarComponent(TypeDstPort, Eq(Scalar(80, 2))),
	).WithID("limit").WithActions(TrafficRateEC(1000), TrafficActionEC(0))

	eng := Compile([]*Rule{limit, mark}, nil) // shuffled; Compile sorts
	d := eng.Classify(Packet{
		DstAddr:  mustAddr("10.1.1.1"),
		HasPorts: true,
		DstPort:  80,
	})
	if len(d.Matched) != 2 {
		t.Fatalf("matched = %v, want both rules to fire", d.Matched)
	}
	if !d.MarkDSCP || d.DSCP != 46 {
		t.Fatalf("DSCP marking not stacked: %+v", d)
	}
	if !d.RateLimit || d.Rate != 1000 {
		t.Fatalf("rate limit not stacked: %+v", d)
	}
	if d.Verdict != VerdictRateLimited {
		t.Fatalf("verdict = %v, want rate-limited", d.Verdict)
	}
}

func TestTerminalStopsChain(t *testing.T) {
	first := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/16")),
	).WithID("terminal").WithActions(
		TrafficMarkingEC(10),
		TrafficActionEC(ActionTerminal),
	)
	lower := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
	).WithID("lower").WithActions(TrafficRateEC(0))

	eng := Compile([]*Rule{lower, first}, nil)
	d := eng.Classify(Packet{DstAddr: mustAddr("10.0.0.2")})
	if len(d.Matched) != 1 || d.Matched[0] != "terminal" {
		t.Fatalf("terminal rule must stop chain, matched = %v", d.Matched)
	}
	if d.Verdict == VerdictDiscard {
		t.Fatal("lower discard rule must not be reached")
	}
}

func TestDiscardStopsChainEvenWithoutTerminalBit(t *testing.T) {
	drop := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/16")),
	).WithID("drop").WithActions(TrafficRateEC(0)) // Terminal bit clear
	lower := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
	).WithID("lower-mark").WithActions(TrafficMarkingEC(46))

	eng := Compile([]*Rule{lower, drop}, nil)
	d := eng.Classify(Packet{DstAddr: mustAddr("10.0.0.9")})
	if d.Verdict != VerdictDiscard {
		t.Fatalf("verdict = %v, want discard", d.Verdict)
	}
	if len(d.Matched) != 1 || d.Matched[0] != "drop" {
		t.Fatalf("discard must terminate chain, matched = %v", d.Matched)
	}
}

func TestRedirectVRFOverride(t *testing.T) {
	var vrfA, vrfB [6]byte
	vrfA[5] = 100
	vrfB[5] = 200
	rule := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
	).WithID("rdr").WithActions(RedirectEC(vrfA), RedirectEC(vrfB))

	action, err := ParseActions(rule.Communities)
	if err != nil {
		t.Fatal(err)
	}
	if !action.Redirect || action.RedirectVRF != vrfA {
		t.Fatalf("first VRF must win, got %+v", action.RedirectVRF)
	}
	if len(action.Conflicts) == 0 {
		t.Fatal("distinct redirect values must record a conflict")
	}

	eng := Compile([]*Rule{rule}, nil)
	d := eng.Classify(Packet{DstAddr: mustAddr("10.0.0.3")})
	if d.Verdict != VerdictRedirect || d.RedirectVRF != vrfA {
		t.Fatalf("redirect decision wrong: %+v", d)
	}
}

func TestRateMinAndDSCPConflicts(t *testing.T) {
	rule := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("0.0.0.0/0")),
	).WithActions(
		TrafficRateEC(5000),
		TrafficRateEC(1000),
		TrafficMarkingEC(8),
		TrafficMarkingEC(20),
	)
	action, _ := ParseActions(rule.Communities)
	if action.RateBytesPerSec != 1000 {
		t.Fatalf("rate = %v, want minimum 1000", action.RateBytesPerSec)
	}
	if action.DSCP != 20 {
		t.Fatalf("dscp = %d, want last value 20", action.DSCP)
	}
	if len(action.Conflicts) < 2 {
		t.Fatalf("expected rate and dscp conflicts, got %+v", action.Conflicts)
	}
}

func TestCompileExcludesInvalidRules(t *testing.T) {
	rib := NewRIB()
	if err := rib.Add(UniRoute{Prefix: MustPrefix("10.0.0.0/8"), OriginAS: 65001}); err != nil {
		t.Fatal(err)
	}
	v := NewValidator(rib)

	good := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
	).WithID("good")
	bad := NewRule(AFIIPv4, 65099,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
	).WithID("bad")

	eng := Compile([]*Rule{bad, good}, v)
	if len(eng.Rules()) != 1 || eng.Rules()[0].Rule.ID != "good" {
		t.Fatal("only the valid rule should be compiled")
	}
	invalid := eng.Invalid()
	if len(invalid) != 1 || invalid[0].Rule.ID != "bad" {
		t.Fatalf("invalid rules = %+v", invalid)
	}
}
