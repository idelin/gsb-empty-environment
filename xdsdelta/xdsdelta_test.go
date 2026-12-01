package xdsdelta_test

import (
	"errors"
	"fmt"
	"sort"
	"strings"
	"testing"
	"time"

	xds "prescreen.local/ps-41b3ae5baa/xdsdelta"
)

var chainTypes = []xds.ResourceType{xds.TypeEDS, xds.TypeCDS, xds.TypeRDS, xds.TypeLDS}

func testEngine(t *testing.T, clock *xds.FakeClock) *xds.Engine {
	t.Helper()
	options := []xds.Option{
		xds.WithBackoffPolicy(xds.BackoffPolicy{Initial: 10 * time.Millisecond, Max: time.Second, Factor: 2}),
	}
	if clock != nil {
		options = append(options, xds.WithClock(clock))
	}
	return xds.NewEngine(options...)
}

func mustPut(t *testing.T, engine *xds.Engine, resource xds.Resource) {
	t.Helper()
	if _, err := engine.Graph().Put(resource); err != nil {
		t.Fatalf("Put %s/%s: %v", resource.Type, resource.Name, err)
	}
}

func mustConnect(t *testing.T, engine *xds.Engine, id, nodeID string) *xds.Connection {
	t.Helper()
	connection, err := engine.ConnectID(id, nodeID)
	if err != nil {
		t.Fatalf("ConnectID %s: %v", id, err)
	}
	return connection
}

func applyRequest(t *testing.T, engine *xds.Engine, connectionID string, request xds.DeltaRequest) *xds.RequestResult {
	t.Helper()
	result, err := engine.ApplyRequest(connectionID, request)
	if err != nil {
		t.Fatalf("ApplyRequest(%s, %s): %v", connectionID, request.Type, err)
	}
	return result
}

func mustFlush(t *testing.T, engine *xds.Engine, connectionID string) *xds.Batch {
	t.Helper()
	batch, err := engine.Flush(connectionID)
	if err != nil {
		t.Fatalf("Flush(%s): %v", connectionID, err)
	}
	return batch
}

func flushExpectIntegrity(t *testing.T, engine *xds.Engine, connectionID string) *xds.IntegrityError {
	t.Helper()
	batch, err := engine.Flush(connectionID)
	if batch != nil {
		t.Fatalf("expected integrity fence to withhold batch, got %+v", batch)
	}
	var integrityError *xds.IntegrityError
	if !errors.As(err, &integrityError) {
		t.Fatalf("expected *IntegrityError, got %T: %v", err, err)
	}
	return integrityError
}

func ackResponse(t *testing.T, engine *xds.Engine, connectionID string, response *xds.DeltaResponse) *xds.RequestResult {
	t.Helper()
	result := applyRequest(t, engine, connectionID, xds.DeltaRequest{
		Type:  response.Type,
		Nonce: response.Nonce,
	})
	if !result.ACK {
		t.Fatalf("expected ACK for %s nonce %s, stale=%v nack=%v", response.Type, response.Nonce, result.StaleNonce, result.NACK)
	}
	return result
}

func nackResponse(t *testing.T, engine *xds.Engine, connectionID string, response *xds.DeltaResponse, detail *xds.ErrorDetail) *xds.RequestResult {
	t.Helper()
	result := applyRequest(t, engine, connectionID, xds.DeltaRequest{
		Type:  response.Type,
		Nonce: response.Nonce,
		Error: detail,
	})
	if !result.NACK {
		t.Fatalf("expected NACK for %s nonce %s, stale=%v ack=%v", response.Type, response.Nonce, result.StaleNonce, result.ACK)
	}
	return result
}

func ackBatch(t *testing.T, engine *xds.Engine, connectionID string, batch *xds.Batch) {
	t.Helper()
	if batch == nil {
		t.Fatal("cannot ACK nil batch")
	}
	for _, response := range batch.Responses {
		ackResponse(t, engine, connectionID, response)
	}
}

func mustSnapshot(t *testing.T, engine *xds.Engine, connectionID string) xds.ConnectionSnapshot {
	t.Helper()
	snapshot, ok := engine.SnapshotConnection(connectionID)
	if !ok {
		t.Fatalf("connection %q not found", connectionID)
	}
	return snapshot
}

func snapshotState(t *testing.T, snapshot xds.ConnectionSnapshot, typ xds.ResourceType, name string) xds.ResourceStateView {
	t.Helper()
	for _, state := range snapshot.Resources {
		if state.Ref.Type == typ && state.Ref.Name == name {
			return state
		}
	}
	t.Fatalf("state for %s/%s not found", typ, name)
	return xds.ResourceStateView{}
}

func chainName(typ xds.ResourceType) string {
	return strings.ToLower(string(typ)) + "-shared"
}

func chainVersion(typ xds.ResourceType, revision string) string {
	return strings.ToLower(string(typ)) + "-" + revision
}

func chainResource(typ xds.ResourceType, revision string) xds.Resource {
	resource := xds.Resource{
		Type:    typ,
		Name:    chainName(typ),
		Version: chainVersion(typ, revision),
		Content: []byte(fmt.Sprintf("%s-config-%s", strings.ToLower(string(typ)), revision)),
	}
	switch typ {
	case xds.TypeCDS:
		resource.Dependencies = []xds.Dependency{{
			Ref:     xds.Ref{Type: xds.TypeEDS, Name: chainName(xds.TypeEDS)},
			Version: chainVersion(xds.TypeEDS, revision),
		}}
	case xds.TypeRDS:
		resource.Dependencies = []xds.Dependency{{
			Ref:     xds.Ref{Type: xds.TypeCDS, Name: chainName(xds.TypeCDS)},
			Version: chainVersion(xds.TypeCDS, revision),
		}}
	case xds.TypeLDS:
		resource.Dependencies = []xds.Dependency{{
			Ref:     xds.Ref{Type: xds.TypeRDS, Name: chainName(xds.TypeRDS)},
			Version: chainVersion(xds.TypeRDS, revision),
		}}
	}
	return resource
}

func putChain(t *testing.T, engine *xds.Engine, revision string) {
	t.Helper()
	for _, typ := range chainTypes {
		mustPut(t, engine, chainResource(typ, revision))
	}
}

func subscribeChain(t *testing.T, engine *xds.Engine, connectionID string) {
	t.Helper()
	for _, typ := range chainTypes {
		applyRequest(t, engine, connectionID, xds.DeltaRequest{
			Type:      typ,
			Subscribe: []string{chainName(typ)},
		})
	}
}

func requireChainBatch(t *testing.T, batch *xds.Batch, revision string) {
	t.Helper()
	if batch == nil {
		t.Fatal("expected chain batch, got nil")
	}
	for _, typ := range chainTypes {
		response := batch.Response(typ)
		if response == nil {
			t.Fatalf("batch %d missing %s response", batch.ID, typ)
		}
		if len(response.Resources) != 1 {
			t.Fatalf("%s response has %d resources, want 1", typ, len(response.Resources))
		}
		wantVersion := chainVersion(typ, revision)
		if gotVersion := response.Resources[0].Version; gotVersion != wantVersion {
			t.Fatalf("%s version = %q, want %q", typ, gotVersion, wantVersion)
		}
		if response.Nonce == "" {
			t.Fatalf("%s response missing nonce", typ)
		}
	}
}

func hasMissingDependency(report *xds.IntegrityError, dependency xds.Ref, reason string) bool {
	for _, missing := range report.Report.Missing {
		if missing.Dependency == dependency && missing.Reason == reason {
			return true
		}
	}
	return false
}

func requireStringSet(t *testing.T, got []string, want []string, label string) {
	t.Helper()
	gotSorted := append([]string(nil), got...)
	wantSorted := append([]string(nil), want...)
	sort.Strings(gotSorted)
	sort.Strings(wantSorted)
	if strings.Join(gotSorted, ",") != strings.Join(wantSorted, ",") {
		t.Fatalf("%s = %v, want %v", label, gotSorted, wantSorted)
	}
}

func TestReferenceIntegrityFence(t *testing.T) {
	clock := xds.NewFakeClock(time.Unix(1700000000, 0))
	engine := testEngine(t, clock)
	connectionID := "ri-agent"
	mustConnect(t, engine, connectionID, "node-ri")
	subscribeChain(t, engine, connectionID)

	mustPut(t, engine, chainResource(xds.TypeLDS, "v1"))
	blocked := flushExpectIntegrity(t, engine, connectionID)
	if !hasMissingDependency(blocked, xds.Ref{Type: xds.TypeRDS, Name: chainName(xds.TypeRDS)}, "missing") {
		t.Fatalf("expected LDS->RDS missing edge, report=%+v", blocked.Report.Missing)
	}

	mustPut(t, engine, chainResource(xds.TypeRDS, "v1"))
	blocked = flushExpectIntegrity(t, engine, connectionID)
	if !hasMissingDependency(blocked, xds.Ref{Type: xds.TypeCDS, Name: chainName(xds.TypeCDS)}, "missing") {
		t.Fatalf("expected RDS->CDS missing edge, report=%+v", blocked.Report.Missing)
	}

	mustPut(t, engine, chainResource(xds.TypeCDS, "v1"))
	blocked = flushExpectIntegrity(t, engine, connectionID)
	if !hasMissingDependency(blocked, xds.Ref{Type: xds.TypeEDS, Name: chainName(xds.TypeEDS)}, "missing") {
		t.Fatalf("expected CDS->EDS missing edge, report=%+v", blocked.Report.Missing)
	}

	mustPut(t, engine, chainResource(xds.TypeEDS, "v1"))
	batch := mustFlush(t, engine, connectionID)
	requireChainBatch(t, batch, "v1")

	snapshot := mustSnapshot(t, engine, connectionID)
	for _, typ := range chainTypes {
		nonce := batch.Response(typ).Nonce
		if snapshot.CurrentNonces[typ] != nonce {
			t.Fatalf("%s current nonce = %q, want %q", typ, snapshot.CurrentNonces[typ], nonce)
		}
	}
	ackBatch(t, engine, connectionID, batch)

	snapshot = mustSnapshot(t, engine, connectionID)
	for _, typ := range chainTypes {
		if got := snapshot.AckedVersion(typ, chainName(typ)); got != chainVersion(typ, "v1") {
			t.Fatalf("%s acked version = %q, want %s", typ, got, chainVersion(typ, "v1"))
		}
	}

	mustPut(t, engine, chainResource(xds.TypeEDS, "v2"))
	blocked = flushExpectIntegrity(t, engine, connectionID)
	if !hasMissingDependency(blocked, xds.Ref{Type: xds.TypeEDS, Name: chainName(xds.TypeEDS)}, "version_mismatch") {
		t.Fatalf("expected pinned EDS v1 mismatch with current v2, report=%+v", blocked.Report.Missing)
	}

	putChain(t, engine, "v2")
	batch = mustFlush(t, engine, connectionID)
	requireChainBatch(t, batch, "v2")
	ackBatch(t, engine, connectionID, batch)

	snapshot = mustSnapshot(t, engine, connectionID)
	for _, typ := range chainTypes {
		if got := snapshot.AckedVersion(typ, chainName(typ)); got != chainVersion(typ, "v2") {
			t.Fatalf("%s acked version = %q, want %s", typ, got, chainVersion(typ, "v2"))
		}
	}
}

func TestWildcardExplicitMixedDelta(t *testing.T) {
	engine := testEngine(t, nil)
	connectionID := "wildcard-agent"
	mustConnect(t, engine, connectionID, "node-wildcard")

	putListener := func(name, version string) {
		mustPut(t, engine, xds.Resource{
			Type:    xds.TypeLDS,
			Name:    name,
			Version: version,
			Content: []byte(name + ":" + version),
		})
	}
	putListener("l1", "v1")
	putListener("l2", "v1")
	putListener("l3", "v1")

	applyRequest(t, engine, connectionID, xds.DeltaRequest{
		Type:      xds.TypeLDS,
		Subscribe: []string{"l1", "l2"},
	})
	batch := mustFlush(t, engine, connectionID)
	response := batch.Response(xds.TypeLDS)
	if response == nil {
		t.Fatal("missing LDS response")
	}
	requireStringSet(t, response.Changes.Added, []string{"l1", "l2"}, "initial added")
	requireStringSet(t, response.Changes.Updated, nil, "initial updated")
	requireStringSet(t, response.Changes.Removed, nil, "initial removed")
	ackBatch(t, engine, connectionID, batch)

	applyRequest(t, engine, connectionID, xds.DeltaRequest{
		Type:      xds.TypeLDS,
		Subscribe: []string{xds.WildcardName, "l3"},
	})
	batch = mustFlush(t, engine, connectionID)
	response = batch.Response(xds.TypeLDS)
	if response == nil {
		t.Fatal("missing wildcard LDS response")
	}
	requireStringSet(t, resourceNames(response.Resources), []string{"l1", "l2", "l3"}, "wildcard resources")
	requireStringSet(t, response.Changes.Added, []string{"l3"}, "wildcard new resource")
	requireStringSet(t, response.Changes.Updated, []string{"l1", "l2"}, "forced resubscribe")
	ackBatch(t, engine, connectionID, batch)

	putListener("l4", "v1")
	putListener("l1", "v2")
	batch = mustFlush(t, engine, connectionID)
	response = batch.Response(xds.TypeLDS)
	requireStringSet(t, response.Changes.Added, []string{"l4"}, "incremental added")
	requireStringSet(t, response.Changes.Updated, []string{"l1"}, "incremental updated")
	requireStringSet(t, response.Changes.Removed, nil, "incremental removed")
	ackBatch(t, engine, connectionID, batch)

	applyRequest(t, engine, connectionID, xds.DeltaRequest{
		Type:        xds.TypeLDS,
		Unsubscribe: []string{"l1"},
	})
	if batch := mustFlush(t, engine, connectionID); batch != nil {
		t.Fatalf("wildcard still covers l1; expected no delta, got %+v", batch)
	}

	applyRequest(t, engine, connectionID, xds.DeltaRequest{
		Type:        xds.TypeLDS,
		Unsubscribe: []string{xds.WildcardName},
	})
	batch = mustFlush(t, engine, connectionID)
	response = batch.Response(xds.TypeLDS)
	if response == nil {
		t.Fatal("expected removal response after wildcard unsubscribe")
	}
	requireStringSet(t, response.Changes.Removed, []string{"l1", "l4"}, "mixed unsubscribe removed")
	requireStringSet(t, resourceNames(response.Resources), nil, "explicit retained resources")
	ackBatch(t, engine, connectionID, batch)

	for _, unsubscribe := range []string{"l3", "l2"} {
		applyRequest(t, engine, connectionID, xds.DeltaRequest{
			Type:        xds.TypeLDS,
			Unsubscribe: []string{unsubscribe},
		})
		batch = mustFlush(t, engine, connectionID)
		response = batch.Response(xds.TypeLDS)
		requireStringSet(t, response.Changes.Removed, []string{unsubscribe}, "explicit unsubscribe")
		ackBatch(t, engine, connectionID, batch)
	}

	applyRequest(t, engine, connectionID, xds.DeltaRequest{
		Type:        xds.TypeLDS,
		Unsubscribe: []string{"l1"},
	})
	if batch := mustFlush(t, engine, connectionID); batch != nil {
		t.Fatalf("l1 was already removed; expected no batch, got %+v", batch)
	}

	snapshot := mustSnapshot(t, engine, connectionID)
	for _, state := range snapshot.Resources {
		if state.Ref.Type == xds.TypeLDS {
			t.Fatalf("expected all LDS states removed after ACK, found %+v", state)
		}
	}
}

func resourceNames(resources []xds.Resource) []string {
	names := make([]string, 0, len(resources))
	for _, resource := range resources {
		names = append(names, resource.Name)
	}
	return names
}
