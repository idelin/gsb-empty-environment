package cilium

import (
	"net"
	"testing"
	"time"
)

func TestAtomicRevisionPublishKeepsOldSnapshotActive(t *testing.T) {
	engine := NewEngine()
	server := addTestEndpoint(t, engine, "server", NewLabelSet("app=server"), "10.0.0.10")

	oldPolicy := &CiliumNetworkPolicy{
		Name:             "upgradeable",
		EndpointSelector: Selector(map[string]string{"app": "server"}),
		Ingress: []IngressRule{{
			From:    []Peer{CIDRPeer("192.0.2.0/24")},
			ToPorts: []PortRule{NewPortRule(ProtocolTCP, PortRange{Start: 80, End: 80})},
			Action:  ActionAllow,
		}},
	}
	if _, err := engine.UpsertPolicy(oldPolicy); err != nil {
		t.Fatalf("initial UpsertPolicy: %v", err)
	}
	oldRevision := engine.Revision()
	oldIP := net.ParseIP("192.0.2.10")
	newIP := net.ParseIP("198.51.100.10")

	entered := make(chan struct{})
	release := make(chan struct{})
	engine.beforePublish = func() {
		close(entered)
		<-release
	}

	type publishResult struct {
		revision PolicyRevision
		err      error
	}
	done := make(chan publishResult, 1)
	newPolicy := &CiliumNetworkPolicy{
		Name:             "upgradeable",
		EndpointSelector: Selector(map[string]string{"app": "server"}),
		Ingress: []IngressRule{{
			From:    []Peer{CIDRPeer("198.51.100.0/24")},
			ToPorts: []PortRule{NewPortRule(ProtocolTCP, PortRange{Start: 80, End: 80})},
			Action:  ActionAllow,
		}},
	}
	go func() {
		revision, err := engine.UpsertPolicy(newPolicy)
		done <- publishResult{revision: revision, err: err}
	}()

	select {
	case <-entered:
	case <-time.After(2 * time.Second):
		t.Fatal("timed out waiting for compilation to reach the publish barrier")
	}

	if got := engine.Revision(); got != oldRevision {
		t.Fatalf("revision changed before atomic publish: got %d want %d", got, oldRevision)
	}
	oldDecision := engine.EvaluateIngress(server, oldIP, ProtocolTCP, 80)
	assertVerdict(t, oldDecision, VerdictAllow)
	if oldDecision.Revision != oldRevision {
		t.Fatalf("old snapshot evaluated with revision %d, want %d", oldDecision.Revision, oldRevision)
	}
	assertVerdict(t, engine.EvaluateIngress(server, newIP, ProtocolTCP, 80), VerdictDeny)

	close(release)
	result := <-done
	if result.err != nil {
		t.Fatalf("upgrade failed: %v", result.err)
	}
	engine.beforePublish = nil
	if result.revision <= oldRevision {
		t.Fatalf("revision did not increase: %d -> %d", oldRevision, result.revision)
	}
	if got := engine.Revision(); got != result.revision {
		t.Fatalf("published revision = %d, want %d", got, result.revision)
	}

	newOldDecision := engine.EvaluateIngress(server, oldIP, ProtocolTCP, 80)
	assertVerdict(t, newOldDecision, VerdictDeny)
	newDecision := engine.EvaluateIngress(server, newIP, ProtocolTCP, 80)
	assertVerdict(t, newDecision, VerdictAllow)
	if newDecision.Revision != result.revision {
		t.Fatalf("new snapshot evaluated with revision %d, want %d", newDecision.Revision, result.revision)
	}
}

func TestPolicyChangeRecompilesOnlyAffectedEndpoints(t *testing.T) {
	engine := NewEngine()
	a := addTestEndpoint(t, engine, "a", NewLabelSet("app=a"), "10.0.0.1")
	b := addTestEndpoint(t, engine, "b", NewLabelSet("app=b"), "10.0.0.2")

	policy := &CiliumNetworkPolicy{
		Name:             "selected",
		EndpointSelector: Selector(map[string]string{"app": "a"}),
		Ingress:          []IngressRule{},
	}
	firstRevision, err := engine.UpsertPolicy(policy)
	if err != nil {
		t.Fatalf("UpsertPolicy: %v", err)
	}
	beforeA := mustEndpointPolicy(t, engine, a.ID)
	beforeB := mustEndpointPolicy(t, engine, b.ID)

	policy.Ingress = []IngressRule{{
		From:    nil,
		ToPorts: []PortRule{NewPortRule(ProtocolTCP, PortRange{Start: 443, End: 443})},
		Action:  ActionAllow,
	}}
	secondRevision, err := engine.UpsertPolicy(policy)
	if err != nil {
		t.Fatalf("UpsertPolicy update: %v", err)
	}
	if secondRevision != firstRevision+1 {
		t.Fatalf("revision = %d, want %d", secondRevision, firstRevision+1)
	}

	afterA := mustEndpointPolicy(t, engine, a.ID)
	afterB := mustEndpointPolicy(t, engine, b.ID)
	if afterA.Ingress == beforeA.Ingress {
		t.Fatal("affected endpoint was not recompiled")
	}
	if afterB.Ingress != beforeB.Ingress || afterB.Egress != beforeB.Egress {
		t.Fatal("unaffected endpoint map was unnecessarily replaced")
	}
	if afterB.Ingress.DefaultDeny() {
		t.Fatal("unaffected endpoint changed default-deny state")
	}
	assertVerdict(t, engine.EvaluateIngress(a, net.ParseIP("203.0.113.5"), ProtocolTCP, 443), VerdictAllow)
	assertVerdict(t, engine.EvaluateIngress(a, net.ParseIP("203.0.113.5"), ProtocolTCP, 80), VerdictDeny)
}

func TestRevisionDoesNotAdvanceOnInvalidPolicy(t *testing.T) {
	engine := NewEngine()
	addTestEndpoint(t, engine, "server", NewLabelSet("app=server"), "10.0.0.10")
	revision := engine.Revision()

	_, err := engine.UpsertPolicy(&CiliumNetworkPolicy{
		Name:             "bad-cidr",
		EndpointSelector: Selector(map[string]string{"app": "server"}),
		Ingress: []IngressRule{{
			From:   []Peer{CIDRPeer("not-a-cidr")},
			Action: ActionAllow,
		}},
	})
	if err == nil {
		t.Fatal("expected invalid CIDR to fail")
	}
	if engine.Revision() != revision {
		t.Fatalf("revision advanced after failed compile: %d -> %d", revision, engine.Revision())
	}
}

func TestStoredPolicyIsIsolatedFromCallerMutation(t *testing.T) {
	engine := NewEngine()
	addTestEndpoint(t, engine, "server", NewLabelSet("app=server"), "10.0.0.10")
	policy := &CiliumNetworkPolicy{
		Name:             "immutable",
		EndpointSelector: Selector(map[string]string{"app": "server"}),
		Ingress:          []IngressRule{},
	}
	if _, err := engine.UpsertPolicy(policy); err != nil {
		t.Fatalf("UpsertPolicy: %v", err)
	}
	policy.Ingress = nil
	stored, ok := engine.GetPolicy("immutable")
	if !ok {
		t.Fatal("stored policy missing")
	}
	if stored.Ingress == nil {
		t.Fatal("caller mutation changed the stored policy")
	}
}

func TestPolicyReplacementReclaimsStaleCIDRIdentities(t *testing.T) {
	engine := NewEngine()
	addTestEndpoint(t, engine, "server", NewLabelSet("app=server"), "10.0.0.10")
	makePolicy := func(cidr string) *CiliumNetworkPolicy {
		return &CiliumNetworkPolicy{
			Name:             "cidr-hot-update",
			EndpointSelector: Selector(map[string]string{"app": "server"}),
			Ingress: []IngressRule{{
				From:   []Peer{CIDRPeer(cidr)},
				Action: ActionAllow,
			}},
		}
	}
	if _, err := engine.UpsertPolicy(makePolicy("10.0.0.0/16")); err != nil {
		t.Fatalf("initial policy: %v", err)
	}
	oldIdentity, ok := engine.LookupIdentity(net.ParseIP("10.0.1.1"))
	if !ok {
		t.Fatal("missing initial CIDR identity")
	}
	if _, err := engine.UpsertPolicy(makePolicy("192.0.2.0/24")); err != nil {
		t.Fatalf("replacement policy: %v", err)
	}
	if _, ok := engine.Allocator().Labels(oldIdentity); ok {
		t.Fatal("stale CIDR identity was not reclaimed after policy replacement")
	}
	if _, ok := engine.LookupIdentity(net.ParseIP("10.0.1.1")); ok {
		t.Fatal("stale CIDR prefix remains in published IPCache")
	}
	if _, ok := engine.LookupIdentity(net.ParseIP("192.0.2.1")); !ok {
		t.Fatal("new CIDR prefix is missing from published IPCache")
	}
}
