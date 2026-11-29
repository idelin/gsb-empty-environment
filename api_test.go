package cilium

import (
	"errors"
	"net"
	"testing"
)

func TestEndpointLifecycleAndIdentityReclaim(t *testing.T) {
	engine := NewEngine()
	oldLabels := NewLabelSet("app=web")
	endpoint, err := engine.AddEndpoint("web", oldLabels, net.ParseIP("10.0.0.10"))
	if err != nil {
		t.Fatalf("AddEndpoint: %v", err)
	}
	oldIdentity := endpoint.Identity
	if _, err := engine.AddEndpoint("web", oldLabels); !errors.Is(err, ErrEndpointExists) {
		t.Fatalf("duplicate AddEndpoint error = %v", err)
	}
	if _, err := engine.AddEndpoint("", oldLabels); !errors.Is(err, ErrInvalidEndpoint) {
		t.Fatalf("empty ID error = %v", err)
	}
	if _, err := engine.AddEndpoint("bad", oldLabels, net.IP{1, 2, 3}); !errors.Is(err, ErrInvalidEndpoint) {
		t.Fatalf("bad IP error = %v", err)
	}

	got, ok := engine.GetEndpoint("web")
	if !ok || got.ID != "web" {
		t.Fatalf("GetEndpoint = %+v,%v", got, ok)
	}
	if len(engine.Endpoints()) != 1 {
		t.Fatalf("Endpoints length = %d, want 1", len(engine.Endpoints()))
	}

	if err := engine.UpdateEndpointLabels("web", NewLabelSet("app=api")); err != nil {
		t.Fatalf("UpdateEndpointLabels: %v", err)
	}
	updated, _ := engine.GetEndpoint("web")
	if updated.Labels["app"] != "api" || updated.Identity == oldIdentity {
		t.Fatalf("endpoint was not relabeled: %+v", updated)
	}
	if engine.Allocator().RefCount(oldIdentity) != 0 {
		t.Fatal("old label identity was not reclaimed")
	}

	if err := engine.UpdateEndpoint("web", NewLabelSet("app=api"), net.ParseIP("10.0.0.11")); err != nil {
		t.Fatalf("UpdateEndpoint: %v", err)
	}
	updated, _ = engine.GetEndpoint("web")
	if !updated.IPs[0].Equal(net.ParseIP("10.0.0.11")) {
		t.Fatalf("endpoint IP not updated: %v", updated.IPs)
	}

	if err := engine.RemoveEndpoint("web"); err != nil {
		t.Fatalf("RemoveEndpoint: %v", err)
	}
	if _, ok := engine.GetEndpoint("web"); ok {
		t.Fatal("removed endpoint is still registered")
	}
	if engine.Allocator().Len() != 0 {
		t.Fatalf("allocator length = %d, want 0", engine.Allocator().Len())
	}
	if err := engine.RemoveEndpoint("web"); !errors.Is(err, ErrEndpointNotFound) {
		t.Fatalf("second RemoveEndpoint error = %v", err)
	}
	if err := engine.UpdateEndpointLabels("missing", NewLabelSet("app=x")); !errors.Is(err, ErrEndpointNotFound) {
		t.Fatalf("update missing endpoint error = %v", err)
	}

	registered, err := engine.RegisterEndpoint(&Endpoint{ID: "registered", Labels: NewLabelSet("app=reg"), IPs: []net.IP{net.ParseIP("10.0.0.12")}})
	if err != nil || registered.Identity == IdentityAny {
		t.Fatalf("RegisterEndpoint = %+v, %v", registered, err)
	}
}

func TestPolicyLifecycleAndReplacement(t *testing.T) {
	engine := NewEngine()
	addTestEndpoint(t, engine, "a", NewLabelSet("app=a"), "10.0.0.1")

	first := &CiliumNetworkPolicy{
		Name:             "first",
		EndpointSelector: Selector(map[string]string{"app": "a"}),
		Ingress:          []IngressRule{},
	}
	revision, err := engine.AddPolicy(first)
	if err != nil || revision == 0 {
		t.Fatalf("AddPolicy revision=%d err=%v", revision, err)
	}
	if got, ok := engine.GetPolicy("first"); !ok || got.Name != "first" {
		t.Fatalf("GetPolicy = %+v,%v", got, ok)
	}
	if len(engine.Policies()) != 1 {
		t.Fatalf("Policies length = %d", len(engine.Policies()))
	}

	if _, err := engine.DeletePolicy("first"); err != nil {
		t.Fatalf("DeletePolicy: %v", err)
	}
	if _, err := engine.DeletePolicy("first"); !errors.Is(err, ErrPolicyNotFound) {
		t.Fatalf("second DeletePolicy error = %v", err)
	}

	second := &CiliumNetworkPolicy{
		Name:             "second",
		EndpointSelector: Selector(map[string]string{"app": "a"}),
		Egress:           []EgressRule{},
	}
	third := &CiliumNetworkPolicy{
		Name:             "third",
		EndpointSelector: Selector(map[string]string{"app": "a"}),
		Ingress: []IngressRule{{
			ToPorts: []PortRule{NewPortRule(ProtocolTCP, SinglePort(443))},
			Action:  ActionAllow,
		}},
	}
	if _, err := engine.ReplacePolicies([]*CiliumNetworkPolicy{second, third}); err != nil {
		t.Fatalf("ReplacePolicies: %v", err)
	}
	if len(engine.Policies()) != 2 {
		t.Fatalf("Policies length = %d, want 2", len(engine.Policies()))
	}
	if _, err := engine.ReplacePolicies([]*CiliumNetworkPolicy{second, second.Clone()}); err == nil {
		t.Fatal("duplicate policy names should fail")
	}
	beforeFailedReplace := engine.Revision()
	if _, err := engine.ReplacePolicies([]*CiliumNetworkPolicy{{
		Name:    "bad",
		Ingress: []IngressRule{{Action: Action(9)}},
	}}); err == nil {
		t.Fatal("invalid policy should fail")
	}
	if engine.Revision() != beforeFailedReplace {
		t.Fatal("revision advanced after failed replacement")
	}

	if _, err := engine.SetPolicies(nil); err != nil {
		t.Fatalf("SetPolicies(nil): %v", err)
	}
	if len(engine.Policies()) != 0 {
		t.Fatal("SetPolicies(nil) did not clear policies")
	}
}

func TestPolicyMapConstructionAndHelpers(t *testing.T) {
	identity := Identity(500)
	policyMap, err := NewPolicyMap(true, []MapEntry{
		{Identity: identity, Protocol: ProtocolTCP, Ports: PortRange{Start: 8000, End: 9000}, Verdict: VerdictAllow},
		{Identity: identity, Protocol: ProtocolTCP, Ports: PortRange{Start: 8080, End: 8090}, Verdict: VerdictDeny},
	})
	if err != nil {
		t.Fatalf("NewPolicyMap: %v", err)
	}
	if !policyMap.DefaultDeny() {
		t.Fatal("default deny not set")
	}
	if policyMap.Lookup(identity, ProtocolTCP, 8000) != VerdictAllow {
		t.Fatal("8000 should be allowed")
	}
	if policyMap.Lookup(identity, ProtocolTCP, 8080) != VerdictDeny {
		t.Fatal("8080 should be denied")
	}
	if policyMap.Lookup(identity, ProtocolTCP, 7000) != VerdictDeny {
		t.Fatal("unmatched port should use default deny")
	}
	table := policyMap.Table()
	if len(table) != policyMap.Len() || len(table) == 0 {
		t.Fatalf("table length = %d, entries = %d", len(table), policyMap.Len())
	}
	if len(policyMap.Entries()) == 0 || policyMap.String() == "" {
		t.Fatal("entry/string helpers returned empty output")
	}
	if policyMap.Entries()[0].String() == "" {
		t.Fatal("MapEntry.String returned empty output")
	}

	invalidCases := [][]MapEntry{
		{{Identity: identity, Protocol: ProtocolTCP, Ports: PortRange{Start: 90, End: 80}, Verdict: VerdictAllow}},
		{{Identity: identity, Protocol: ProtocolTCP, Ports: SinglePort(80), Verdict: Verdict(9)}},
		{{Identity: MaxIdentity + 1, Protocol: ProtocolTCP, Ports: SinglePort(80), Verdict: VerdictAllow}},
	}
	for _, entries := range invalidCases {
		if _, err := NewPolicyMap(false, entries); err == nil {
			t.Fatalf("NewPolicyMap accepted invalid entries: %+v", entries)
		}
	}
}

func TestProtocolAndPortParsingHelpers(t *testing.T) {
	tests := []struct {
		value string
		want  Protocol
	}{
		{"", ProtocolAny},
		{"any", ProtocolAny},
		{"tcp", ProtocolTCP},
		{"UDP", ProtocolUDP},
		{"icmp6", ProtocolICMPv6},
		{"sctp", ProtocolSCTP},
		{"17", ProtocolUDP},
	}
	for _, test := range tests {
		got, err := ParseProtocol(test.value)
		if err != nil || got != test.want {
			t.Errorf("ParseProtocol(%q) = %d,%v, want %d", test.value, got, err, test.want)
		}
	}
	if _, err := ParseProtocol("invalid"); err == nil {
		t.Fatal("invalid protocol should fail")
	}
	if ProtocolTCP.String() != "TCP" || Protocol(200).String() != "200" {
		t.Fatal("protocol String mismatch")
	}

	portTests := []struct {
		value string
		want  PortRange
	}{
		{"80", SinglePort(80)},
		{"8000-9000", PortRange{Start: 8000, End: 9000}},
		{"0", AllPorts},
	}
	for _, test := range portTests {
		got, err := ParsePortRange(test.value)
		if err != nil || got != test.want {
			t.Errorf("ParsePortRange(%q) = %+v,%v, want %+v", test.value, got, err, test.want)
		}
	}
	for _, value := range []string{"", "1-2-3", "9-1", "x"} {
		if _, err := ParsePortRange(value); err == nil {
			t.Errorf("ParsePortRange(%q) should fail", value)
		}
	}
	if _, err := NewPortRange(90, 80); err == nil {
		t.Fatal("NewPortRange(90,80) should fail")
	}
	if !AllPorts.Contains(65535) || !SinglePort(80).Contains(80) || SinglePort(80).Contains(81) {
		t.Fatal("PortRange.Contains mismatch")
	}
	if SinglePort(80).String() != "80" || (PortRange{Start: 80, End: 90}).String() != "80-90" || AllPorts.String() != "0" {
		t.Fatal("PortRange.String mismatch")
	}
	if VerdictAllow.String() != "allow" || !VerdictAllow.Allowed() || VerdictDeny.Allowed() {
		t.Fatal("verdict helpers mismatch")
	}
	if ActionAllow.String() != "Allow" || ActionDeny.String() != "Deny" {
		t.Fatal("action String mismatch")
	}
}

func TestCIDRSelectorAndIPCacheValidation(t *testing.T) {
	if _, err := ParseCIDRSelector("10.0.0.0/8", "10.1.0.0/16"); err != nil {
		t.Fatalf("ParseCIDRSelector: %v", err)
	}
	if _, err := ParseCIDRSelector("bad"); err == nil {
		t.Fatal("invalid selector should fail")
	}
	if _, err := ParseCIDRSelector("10.0.0.0/8", "2001:db8::/32"); err == nil {
		t.Fatal("mixed families should fail")
	}

	cache := NewIPCache()
	if cache.Len() != 0 || len(cache.Entries()) != 0 {
		t.Fatal("new cache should be empty")
	}
	if err := cache.Insert(nil, 1); err == nil {
		t.Fatal("nil prefix should fail")
	}
	if err := cache.Insert(&net.IPNet{IP: net.ParseIP("10.0.0.1"), Mask: net.CIDRMask(33, 32)}, 1); err == nil {
		t.Fatal("malformed mask should fail")
	}
	if err := cache.InsertCIDR("10.0.0.0/8", MaxIdentity+1); err == nil {
		t.Fatal("oversized identity should fail")
	}
	if _, ok := cache.LookupString("not-an-ip"); ok {
		t.Fatal("invalid IP should not match")
	}
	if got := cache.LookupOrDefault(net.ParseIP("10.0.0.1"), IdentityWorld); got != IdentityWorld {
		t.Fatalf("LookupOrDefault = %d, want %d", got, IdentityWorld)
	}
	if cache.Delete(nil) || cache.Delete(mustPrefix(t, "10.0.0.0/8")) {
		t.Fatal("Delete should return false for absent prefixes")
	}
	if got := CIDRMinus(nil, mustPrefix(t, "10.0.0.0/8")); got != nil {
		t.Fatalf("CIDRMinus(nil) = %v", got)
	}
}

func TestLabelAndIdentityHelperMethods(t *testing.T) {
	labels := NewLabelSet("app=web", "tier=frontend", "=ignored", "debug")
	if labels.With("tier", "edge")["tier"] != "edge" {
		t.Fatal("With did not override")
	}
	if !labels.Equal(LabelsFromMap(map[string]string{"app": "web", "tier": "frontend", "debug": ""})) {
		t.Fatal("Equal should ignore map order and bare labels")
	}
	sorted := labels.Sorted()
	if len(sorted) != 3 || sorted[0] != "app=web" {
		t.Fatalf("Sorted = %v", sorted)
	}

	allocator := NewIdentityAllocator()
	id, err := allocator.GetOrAllocate(labels)
	if err != nil {
		t.Fatalf("GetOrAllocate: %v", err)
	}
	if got, ok := allocator.Lookup(labels); !ok || got != id {
		t.Fatalf("Lookup = %d,%v", got, ok)
	}
	if err := allocator.Acquire(id); err != nil {
		t.Fatalf("Acquire: %v", err)
	}
	if allocator.RefCount(id) != 2 {
		t.Fatalf("RefCount = %d, want 2", allocator.RefCount(id))
	}
	if err := allocator.ReleaseLabels(labels); err != nil {
		t.Fatalf("ReleaseLabels: %v", err)
	}
	if err := allocator.Release(id); err != nil {
		t.Fatalf("Release: %v", err)
	}
	if len(allocator.IdentitySet()) != 0 {
		t.Fatalf("IdentitySet = %v", allocator.IdentitySet())
	}
	if err := allocator.Release(id); !errors.Is(err, ErrUnknownIdentity) {
		t.Fatalf("Release unknown error = %v", err)
	}
	if err := allocator.Acquire(id); !errors.Is(err, ErrUnknownIdentity) {
		t.Fatalf("Acquire unknown error = %v", err)
	}

	badSelector := LabelSelector{MatchExpressions: []LabelRequirement{{Key: "x", Operator: MatchIn}}}
	if badSelector.Validate() == nil {
		t.Fatal("In selector without values should fail validation")
	}
	if (LabelSelector{MatchLabels: map[string]string{"": "x"}}).Validate() == nil {
		t.Fatal("empty selector key should fail validation")
	}
	if (LabelSelector{MatchExpressions: []LabelRequirement{{Key: "x", Operator: "Bad"}}}).Validate() == nil {
		t.Fatal("bad operator should fail validation")
	}
}
