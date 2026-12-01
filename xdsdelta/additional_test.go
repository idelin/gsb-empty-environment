package xdsdelta_test

import (
	"testing"
	"time"

	xds "prescreen.local/ps-41b3ae5baa/xdsdelta"
)

func TestGraphDeleteProducesRemovedDelta(t *testing.T) {
	engine := testEngine(t, nil)
	connectionID := "graph-delete-agent"
	mustConnect(t, engine, connectionID, "node-graph-delete")

	mustPut(t, engine, xds.Resource{Type: xds.TypeLDS, Name: "l1", Version: "v1", Content: []byte("l1")})
	mustPut(t, engine, xds.Resource{Type: xds.TypeLDS, Name: "l2", Version: "v1", Content: []byte("l2")})
	applyRequest(t, engine, connectionID, xds.DeltaRequest{
		Type:      xds.TypeLDS,
		Subscribe: []string{xds.WildcardName},
	})
	firstBatch := mustFlush(t, engine, connectionID)
	requireStringSet(t, firstBatch.Response(xds.TypeLDS).Changes.Added, []string{"l1", "l2"}, "initial wildcard")
	ackBatch(t, engine, connectionID, firstBatch)

	if !engine.Graph().Delete(xds.Ref{Type: xds.TypeLDS, Name: "l2"}) {
		t.Fatal("expected graph delete to remove l2")
	}
	deleteBatch := mustFlush(t, engine, connectionID)
	response := deleteBatch.Response(xds.TypeLDS)
	if response == nil {
		t.Fatal("expected removal response")
	}
	requireStringSet(t, response.Changes.Removed, []string{"l2"}, "graph deletion removed")
	requireStringSet(t, resourceNames(response.Resources), nil, "deleted resource must not be sent")
	ackBatch(t, engine, connectionID, deleteBatch)

	snapshot := mustSnapshot(t, engine, connectionID)
	if snapshot.AckedVersion(xds.TypeLDS, "l1") != "v1" {
		t.Fatalf("l1 should remain acked: %+v", snapshot.Resources)
	}
	if got := snapshot.AckedVersion(xds.TypeLDS, "l2"); got != "" {
		t.Fatalf("removed and ACKed l2 state should be deleted, got %q", got)
	}
	if engine.ConnectionCount() != 1 {
		t.Fatalf("ConnectionCount = %d, want 1", engine.ConnectionCount())
	}
}

func TestResourceTypeWireNames(t *testing.T) {
	cases := []struct {
		input string
		want  xds.ResourceType
	}{
		{"CDS", xds.TypeCDS},
		{"eds", xds.TypeEDS},
		{"Lds", xds.TypeLDS},
		{"RDS", xds.TypeRDS},
		{xds.TypeCDS.TypeURL(), xds.TypeCDS},
		{xds.TypeEDS.TypeURL(), xds.TypeEDS},
		{xds.TypeLDS.TypeURL(), xds.TypeLDS},
		{xds.TypeRDS.TypeURL(), xds.TypeRDS},
	}
	for _, tc := range cases {
		got, ok := xds.ParseResourceType(tc.input)
		if !ok || got != tc.want {
			t.Fatalf("ParseResourceType(%q) = (%q,%v), want (%q,true)", tc.input, got, ok, tc.want)
		}
	}
	if _, ok := xds.ParseResourceType("UNKNOWN"); ok {
		t.Fatal("unknown resource type should not parse")
	}
	for _, typ := range []xds.ResourceType{xds.TypeCDS, xds.TypeEDS, xds.TypeLDS, xds.TypeRDS} {
		if !typ.Valid() || typ.TypeURL() == "" {
			t.Fatalf("type %s invalid or missing URL", typ)
		}
	}
}

func TestNACKRemovalBackoff(t *testing.T) {
	clock := xds.NewFakeClock(time.Date(2026, 3, 4, 5, 6, 7, 0, time.UTC))
	engine := testEngine(t, clock)
	connectionID := "removal-nack-agent"
	mustConnect(t, engine, connectionID, "node-removal-nack")

	mustPut(t, engine, xds.Resource{Type: xds.TypeLDS, Name: "l1", Version: "v1", Content: []byte("l1")})
	applyRequest(t, engine, connectionID, xds.DeltaRequest{
		Type:      xds.TypeLDS,
		Subscribe: []string{"l1"},
	})
	initial := mustFlush(t, engine, connectionID)
	ackBatch(t, engine, connectionID, initial)

	applyRequest(t, engine, connectionID, xds.DeltaRequest{
		Type:        xds.TypeLDS,
		Unsubscribe: []string{"l1"},
	})
	removal := mustFlush(t, engine, connectionID)
	removalResponse := removal.Response(xds.TypeLDS)
	requireStringSet(t, removalResponse.Changes.Removed, []string{"l1"}, "removal delta")
	nackResponse(t, engine, connectionID, removalResponse, &xds.ErrorDetail{Code: 5, Message: "removal rejected"})

	if batch := mustFlush(t, engine, connectionID); batch != nil {
		t.Fatalf("removal retry must enter backoff, got %+v", batch)
	}
	snapshot := mustSnapshot(t, engine, connectionID)
	state := snapshotState(t, snapshot, xds.TypeLDS, "l1")
	if !state.RemovalFailed || state.FailureCount != 1 || state.RetryDelay != 10*time.Millisecond {
		t.Fatalf("unexpected removal NACK state: %+v", state)
	}

	clock.Advance(9 * time.Millisecond)
	if batch := mustFlush(t, engine, connectionID); batch != nil {
		t.Fatal("removal retry before deadline must be suppressed")
	}
	clock.Advance(time.Millisecond)
	retry := mustFlush(t, engine, connectionID)
	retryResponse := retry.Response(xds.TypeLDS)
	requireStringSet(t, retryResponse.Changes.Removed, []string{"l1"}, "removal retry")
	ackResponse(t, engine, connectionID, retryResponse)

	snapshot = mustSnapshot(t, engine, connectionID)
	if got := snapshot.AckedVersion(xds.TypeLDS, "l1"); got != "" {
		t.Fatalf("ACKed removal should delete state, got acked=%q", got)
	}
}
