package cilium

import (
	"net"
	"reflect"
	"testing"
)

func TestDefaultDenyIsIndependentPerDirection(t *testing.T) {
	engine := NewEngine()
	server := addTestEndpoint(t, engine, "server", NewLabelSet("app=server"), "10.0.0.10")
	other := addTestEndpoint(t, engine, "other", NewLabelSet("app=other"), "10.0.0.11")
	sourceIP := net.ParseIP("192.0.2.10")

	// A selected policy with only a deny rule still activates ingress default
	// deny. Egress is not declared and must remain default allow.
	_, err := engine.UpsertPolicy(&CiliumNetworkPolicy{
		Name:             "ingress-deny-only",
		EndpointSelector: Selector(map[string]string{"app": "server"}),
		Ingress:          []IngressRule{{Action: ActionDeny}},
	})
	if err != nil {
		t.Fatalf("UpsertPolicy: %v", err)
	}

	assertVerdict(t, engine.EvaluateIngress(server, sourceIP, ProtocolTCP, 80), VerdictDeny)
	assertVerdict(t, engine.Evaluate(server, sourceIP, ProtocolTCP, 80), VerdictAllow)
	assertVerdict(t, engine.EvaluateIngress(other, sourceIP, ProtocolTCP, 80), VerdictAllow)
	assertVerdict(t, engine.Evaluate(other, sourceIP, ProtocolTCP, 80), VerdictAllow)

	serverPolicy, _, ok := engine.EndpointPolicy(server.ID)
	if !ok {
		t.Fatal("missing server policy")
	}
	if !serverPolicy.Ingress.DefaultDeny() {
		t.Fatal("ingress should be default deny")
	}
	if serverPolicy.Egress.DefaultDeny() {
		t.Fatal("egress must not be affected by an ingress-only policy")
	}

	// An explicitly empty egress rule list also activates egress default deny
	// without changing ingress.
	_, err = engine.UpsertPolicy(&CiliumNetworkPolicy{
		Name:             "egress-empty",
		EndpointSelector: Selector(map[string]string{"app": "server"}),
		Egress:           []EgressRule{},
	})
	if err != nil {
		t.Fatalf("UpsertPolicy egress: %v", err)
	}
	assertVerdict(t, engine.Evaluate(server, sourceIP, ProtocolTCP, 80), VerdictDeny)
	assertVerdict(t, engine.EvaluateIngress(server, sourceIP, ProtocolTCP, 80), VerdictDeny)

	serverPolicy, _, _ = engine.EndpointPolicy(server.ID)
	if !serverPolicy.Ingress.DefaultDeny() || !serverPolicy.Egress.DefaultDeny() {
		t.Fatal("both directions should now be default deny")
	}
}

func TestEmptyIngressSliceActivatesDefaultDenyOnlyForIngress(t *testing.T) {
	engine := NewEngine()
	server := addTestEndpoint(t, engine, "server", NewLabelSet("app=server"), "10.0.0.10")

	_, err := engine.UpsertPolicy(&CiliumNetworkPolicy{
		Name:             "empty-ingress",
		EndpointSelector: Selector(map[string]string{"app": "server"}),
		Ingress:          []IngressRule{},
	})
	if err != nil {
		t.Fatalf("UpsertPolicy: %v", err)
	}

	policy, _, _ := engine.EndpointPolicy(server.ID)
	if !policy.Ingress.DefaultDeny() {
		t.Fatal("empty ingress slice should activate ingress default deny")
	}
	if policy.Egress.DefaultDeny() {
		t.Fatal("undeclared egress must remain default allow")
	}
	assertVerdict(t, engine.EvaluateIngress(server, net.ParseIP("203.0.113.9"), ProtocolUDP, 53), VerdictDeny)
	assertVerdict(t, engine.Evaluate(server, net.ParseIP("203.0.113.9"), ProtocolUDP, 53), VerdictAllow)
}

func TestPortRangeAllowDenyInterleaving(t *testing.T) {
	engine := NewEngine()
	server := addTestEndpoint(t, engine, "server", NewLabelSet("app=server"), "10.0.0.10")
	client := addTestEndpoint(t, engine, "client", NewLabelSet("app=client"), "10.0.0.20")
	clientPeer := EndpointPeer(Selector(map[string]string{"app": "client"}))

	_, err := engine.UpsertPolicy(&CiliumNetworkPolicy{
		Name:             "port-split",
		EndpointSelector: Selector(map[string]string{"app": "server"}),
		Ingress: []IngressRule{
			{
				From:    []Peer{clientPeer},
				ToPorts: []PortRule{NewPortRule(ProtocolTCP, PortRange{Start: 8000, End: 9000})},
				Action:  ActionAllow,
			},
			{
				From:    []Peer{clientPeer},
				ToPorts: []PortRule{NewPortRule(ProtocolTCP, PortRange{Start: 8080, End: 8090})},
				Action:  ActionDeny,
			},
		},
	})
	if err != nil {
		t.Fatalf("UpsertPolicy: %v", err)
	}

	clientIP := client.IPs[0]
	cases := []struct {
		port uint16
		want Verdict
	}{
		{7999, VerdictDeny},
		{8000, VerdictAllow},
		{8079, VerdictAllow},
		{8080, VerdictDeny},
		{8085, VerdictDeny},
		{8090, VerdictDeny},
		{8091, VerdictAllow},
		{9000, VerdictAllow},
		{9001, VerdictDeny},
	}
	for _, test := range cases {
		assertVerdict(t, engine.EvaluateIngress(server, clientIP, ProtocolTCP, test.port), test.want)
	}

	serverPolicy := mustEndpointPolicy(t, engine, server.ID)
	allowPorts, denyPorts := entriesFor(serverPolicy.Ingress, mustIdentity(t, engine, "10.0.0.20"), ProtocolTCP)
	if !reflect.DeepEqual(allowPorts, []PortRange{{8000, 8079}, {8091, 9000}}) {
		t.Fatalf("allow ranges = %v, want [8000-8079 8091-9000]", allowPorts)
	}
	if !reflect.DeepEqual(denyPorts, []PortRange{{8080, 8090}}) {
		t.Fatalf("deny ranges = %v, want [8080-8090]", denyPorts)
	}
}

func TestWildcardPortZeroDenyOverridesSpecificAllow(t *testing.T) {
	engine := NewEngine()
	server := addTestEndpoint(t, engine, "server", NewLabelSet("app=server"), "10.0.0.10")
	client := addTestEndpoint(t, engine, "client", NewLabelSet("app=client"), "10.0.0.20")
	clientPeer := EndpointPeer(Selector(map[string]string{"app": "client"}))

	_, err := engine.UpsertPolicy(&CiliumNetworkPolicy{
		Name:             "wildcard-port-deny",
		EndpointSelector: Selector(map[string]string{"app": "server"}),
		Ingress: []IngressRule{
			{
				From:    []Peer{clientPeer},
				ToPorts: []PortRule{NewPortRule(ProtocolTCP, PortRange{Start: 8000, End: 9000})},
				Action:  ActionAllow,
			},
			{
				From:    []Peer{clientPeer},
				ToPorts: []PortRule{NewPortRule(ProtocolAny, AllPorts)},
				Action:  ActionDeny,
			},
		},
	})
	if err != nil {
		t.Fatalf("UpsertPolicy: %v", err)
	}

	clientIP := client.IPs[0]
	for _, port := range []uint16{0, 79, 80, 8080, 9000, 65535} {
		assertVerdict(t, engine.EvaluateIngress(server, clientIP, ProtocolTCP, port), VerdictDeny)
	}
	policy := mustEndpointPolicy(t, engine, server.ID)
	allowPorts, denyPorts := entriesFor(policy.Ingress, mustIdentity(t, engine, "10.0.0.20"), ProtocolTCP)
	if len(allowPorts) != 0 {
		t.Fatalf("wildcard deny must remove all allows, got %v", allowPorts)
	}
	if !reflect.DeepEqual(denyPorts, []PortRange{{0, 65535}}) {
		t.Fatalf("deny ranges = %v, want wildcard", denyPorts)
	}
}

func TestCIDRExceptNeverMatchesExcludedSubnets(t *testing.T) {
	engine := NewEngine()
	server := addTestEndpoint(t, engine, "server", NewLabelSet("app=server"), "10.100.0.10")

	_, err := engine.UpsertPolicy(&CiliumNetworkPolicy{
		Name:             "cidr-except",
		EndpointSelector: Selector(map[string]string{"app": "server"}),
		Ingress: []IngressRule{{
			From: []Peer{CIDRPeer("10.0.0.0/16", "10.0.1.0/24", "10.0.2.128/25")},
			ToPorts: []PortRule{
				NewPortRule(ProtocolTCP, PortRange{Start: 443, End: 443}),
			},
			Action: ActionAllow,
		}},
	})
	if err != nil {
		t.Fatalf("UpsertPolicy: %v", err)
	}

	cases := []struct {
		ip   string
		want Verdict
	}{
		{"10.0.0.1", VerdictAllow},
		{"10.0.0.255", VerdictAllow},
		{"10.0.1.1", VerdictDeny},
		{"10.0.1.255", VerdictDeny},
		{"10.0.2.0", VerdictAllow},
		{"10.0.2.127", VerdictAllow},
		{"10.0.2.128", VerdictDeny},
		{"10.0.2.255", VerdictDeny},
		{"10.0.3.1", VerdictAllow},
		{"10.0.255.1", VerdictAllow},
		{"10.1.0.1", VerdictDeny},
	}
	for _, test := range cases {
		decision := engine.EvaluateIngress(server, net.ParseIP(test.ip), ProtocolTCP, 443)
		assertVerdict(t, decision, test.want)
		if test.want == VerdictAllow && decision.PeerIdentity == IdentityWorld {
			t.Errorf("allowed IP %s resolved to world identity", test.ip)
		}
	}

	if _, ok := engine.LookupIdentity(net.ParseIP("10.0.1.5")); ok {
		t.Fatal("excluded IP must not match any parent allow identity")
	}
	if _, ok := engine.LookupIdentity(net.ParseIP("10.0.2.128")); ok {
		t.Fatal("second excluded IP must not match any parent allow identity")
	}
	if identity, ok := engine.LookupIdentity(net.ParseIP("10.0.3.1")); !ok || identity == IdentityWorld {
		t.Fatalf("permitted IP should have a dedicated CIDR identity, got %d,%v", identity, ok)
	}
	firstIdentity := mustIdentity(t, engine, "10.0.0.1")
	secondIdentity := mustIdentity(t, engine, "10.0.3.1")
	thirdIdentity := mustIdentity(t, engine, "10.0.255.1")
	if firstIdentity == secondIdentity || firstIdentity == thirdIdentity || secondIdentity == thirdIdentity {
		t.Fatal("disjoint output prefixes must have independent CIDR identities")
	}
}

func TestL3WildcardDenyOverridesSpecificCIDRAllow(t *testing.T) {
	engine := NewEngine()
	server := addTestEndpoint(t, engine, "server", NewLabelSet("app=server"), "10.100.0.10")

	_, err := engine.UpsertPolicy(&CiliumNetworkPolicy{
		Name:             "wildcard-l3-deny",
		EndpointSelector: Selector(map[string]string{"app": "server"}),
		Ingress: []IngressRule{
			{
				From:    []Peer{CIDRPeer("10.0.0.0/8")},
				ToPorts: []PortRule{NewPortRule(ProtocolTCP, PortRange{Start: 8000, End: 9000})},
				Action:  ActionAllow,
			},
			{
				From:    nil,
				ToPorts: []PortRule{NewPortRule(ProtocolTCP, PortRange{Start: 8080, End: 8090})},
				Action:  ActionDeny,
			},
		},
	})
	if err != nil {
		t.Fatalf("UpsertPolicy: %v", err)
	}

	sourceIP := net.ParseIP("10.1.2.3")
	assertVerdict(t, engine.EvaluateIngress(server, sourceIP, ProtocolTCP, 8000), VerdictAllow)
	assertVerdict(t, engine.EvaluateIngress(server, sourceIP, ProtocolTCP, 8080), VerdictDeny)
	assertVerdict(t, engine.EvaluateIngress(server, sourceIP, ProtocolTCP, 8090), VerdictDeny)
	assertVerdict(t, engine.EvaluateIngress(server, sourceIP, ProtocolTCP, 8500), VerdictAllow)
}

func TestEgressPolicyUsesDestinationIdentityAndDefaultDeny(t *testing.T) {
	engine := NewEngine()
	client := addTestEndpoint(t, engine, "client", NewLabelSet("app=client"), "10.0.0.20")
	server := addTestEndpoint(t, engine, "server", NewLabelSet("app=server"), "10.0.0.10")

	_, err := engine.UpsertPolicy(&CiliumNetworkPolicy{
		Name:             "client-egress",
		EndpointSelector: Selector(map[string]string{"app": "client"}),
		Egress: []EgressRule{{
			To:      []Peer{EndpointPeer(Selector(map[string]string{"app": "server"}))},
			ToPorts: []PortRule{NewPortRule(ProtocolTCP, PortRange{Start: 443, End: 443})},
			Action:  ActionAllow,
		}},
	})
	if err != nil {
		t.Fatalf("UpsertPolicy: %v", err)
	}

	serverIP := server.IPs[0]
	assertVerdict(t, engine.Evaluate(client, serverIP, ProtocolTCP, 443), VerdictAllow)
	assertVerdict(t, engine.Evaluate(client, serverIP, ProtocolTCP, 80), VerdictDeny)
	assertVerdict(t, engine.EvaluateIngress(client, serverIP, ProtocolTCP, 443), VerdictAllow)

	policy := mustEndpointPolicy(t, engine, client.ID)
	if !policy.Egress.DefaultDeny() {
		t.Fatal("egress policy must activate egress default deny")
	}
	if policy.Ingress.DefaultDeny() {
		t.Fatal("ingress must remain default allow")
	}
}

func TestProtocolWildcardAllowAndSpecificDeny(t *testing.T) {
	engine := NewEngine()
	server := addTestEndpoint(t, engine, "server", NewLabelSet("app=server"), "10.0.0.10")
	client := addTestEndpoint(t, engine, "client", NewLabelSet("app=client"), "10.0.0.20")
	clientPeer := EndpointPeer(Selector(map[string]string{"app": "client"}))

	_, err := engine.UpsertPolicy(&CiliumNetworkPolicy{
		Name:             "protocol-overlap",
		EndpointSelector: Selector(map[string]string{"app": "server"}),
		Ingress: []IngressRule{
			{
				From:    []Peer{clientPeer},
				ToPorts: []PortRule{NewPortRule(ProtocolAny, PortRange{Start: 8000, End: 9000})},
				Action:  ActionAllow,
			},
			{
				From:    []Peer{clientPeer},
				ToPorts: []PortRule{NewPortRule(ProtocolTCP, PortRange{Start: 8080, End: 8090})},
				Action:  ActionDeny,
			},
		},
	})
	if err != nil {
		t.Fatalf("UpsertPolicy: %v", err)
	}

	clientIP := client.IPs[0]
	assertVerdict(t, engine.EvaluateIngress(server, clientIP, ProtocolTCP, 8080), VerdictDeny)
	assertVerdict(t, engine.EvaluateIngress(server, clientIP, ProtocolUDP, 8080), VerdictAllow)
	assertVerdict(t, engine.EvaluateIngress(server, clientIP, ProtocolTCP, 8500), VerdictAllow)
	assertVerdict(t, engine.EvaluateIngress(server, clientIP, ProtocolUDP, 8500), VerdictAllow)
}

func TestIPv6CIDRExceptPolicy(t *testing.T) {
	engine := NewEngine()
	server := addTestEndpoint(t, engine, "server", NewLabelSet("app=server"), "2001:db8:ffff::10")

	_, err := engine.UpsertPolicy(&CiliumNetworkPolicy{
		Name:             "ipv6-cidr",
		EndpointSelector: Selector(map[string]string{"app": "server"}),
		Ingress: []IngressRule{{
			From:    []Peer{CIDRPeer("2001:db8::/32", "2001:db8:1::/48")},
			ToPorts: []PortRule{NewPortRule(ProtocolTCP, PortRange{Start: 443, End: 443})},
			Action:  ActionAllow,
		}},
	})
	if err != nil {
		t.Fatalf("UpsertPolicy: %v", err)
	}
	assertVerdict(t, engine.EvaluateIngress(server, net.ParseIP("2001:db8:2::1"), ProtocolTCP, 443), VerdictAllow)
	assertVerdict(t, engine.EvaluateIngress(server, net.ParseIP("2001:db8:1::1"), ProtocolTCP, 443), VerdictDeny)
}

func addTestEndpoint(t *testing.T, engine *Engine, id string, labels LabelSet, ips ...string) *Endpoint {
	t.Helper()
	parsed := make([]net.IP, 0, len(ips))
	for _, ip := range ips {
		value := net.ParseIP(ip)
		if value == nil {
			t.Fatalf("bad test IP %q", ip)
		}
		parsed = append(parsed, value)
	}
	endpoint, err := engine.AddEndpoint(id, labels, parsed...)
	if err != nil {
		t.Fatalf("AddEndpoint(%s): %v", id, err)
	}
	return endpoint
}

func assertVerdict(t *testing.T, decision Decision, want Verdict) {
	t.Helper()
	if decision.Verdict != want {
		t.Fatalf("verdict = %s, want %s (decision=%+v)", decision.Verdict, want, decision)
	}
}

func mustEndpointPolicy(t *testing.T, engine *Engine, id string) *EndpointPolicy {
	t.Helper()
	policy, _, ok := engine.EndpointPolicy(id)
	if !ok {
		t.Fatalf("missing endpoint policy for %s", id)
	}
	return policy
}

func mustIdentity(t *testing.T, engine *Engine, address string) Identity {
	t.Helper()
	identity, ok := engine.LookupIdentity(net.ParseIP(address))
	if !ok {
		t.Fatalf("no identity for %s", address)
	}
	return identity
}

func entriesFor(policyMap *PolicyMap, identity Identity, protocol Protocol) ([]PortRange, []PortRange) {
	var allow, deny []PortRange
	for _, entry := range policyMap.entries {
		if entry.Identity != identity || entry.Protocol != protocol {
			continue
		}
		if entry.Verdict == VerdictAllow {
			allow = append(allow, entry.Ports)
		} else {
			deny = append(deny, entry.Ports)
		}
	}
	return allow, deny
}
