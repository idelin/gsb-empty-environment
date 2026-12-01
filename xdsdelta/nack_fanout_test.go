package xdsdelta_test

import (
	"fmt"
	"strings"
	"sync"
	"testing"
	"time"

	xds "prescreen.local/ps-41b3ae5baa/xdsdelta"
)

func TestStaleNonceAndNACKBackoff(t *testing.T) {
	clock := xds.NewFakeClock(time.Date(2026, 1, 2, 3, 4, 5, 0, time.UTC))
	engine := testEngine(t, clock)
	connectionID := "nack-version-agent"
	mustConnect(t, engine, connectionID, "node-nack-version")

	mustPut(t, engine, xds.Resource{
		Type:    xds.TypeCDS,
		Name:    "c1",
		Version: "c1-v1",
		Content: []byte("cluster-v1"),
	})
	applyRequest(t, engine, connectionID, xds.DeltaRequest{
		Type:      xds.TypeCDS,
		Subscribe: []string{"c1"},
	})
	firstBatch := mustFlush(t, engine, connectionID)
	firstResponse := firstBatch.Response(xds.TypeCDS)
	if firstResponse == nil || len(firstResponse.Resources) != 1 {
		t.Fatalf("unexpected first CDS response: %+v", firstResponse)
	}

	staleResult := applyRequest(t, engine, connectionID, xds.DeltaRequest{
		Type:  xds.TypeCDS,
		Nonce: "expired-or-unknown-nonce",
	})
	if !staleResult.StaleNonce || staleResult.ACK || staleResult.NACK {
		t.Fatalf("unknown nonce must be ignored as stale: %+v", staleResult)
	}

	snapshot := mustSnapshot(t, engine, connectionID)
	state := snapshotState(t, snapshot, xds.TypeCDS, "c1")
	if state.AckedVersion != "" {
		t.Fatalf("no ACK expected before real ACK, got acked=%q", state.AckedVersion)
	}

	nackResponse(t, engine, connectionID, firstResponse, &xds.ErrorDetail{
		Code:    3,
		Message: "invalid cluster configuration",
	})
	snapshot = mustSnapshot(t, engine, connectionID)
	state = snapshotState(t, snapshot, xds.TypeCDS, "c1")
	if state.AckedVersion != "" {
		t.Fatalf("NACK must retain last confirmed version, got %q", state.AckedVersion)
	}
	if state.FailedVersion != "c1-v1" {
		t.Fatalf("FailedVersion = %q, want c1-v1", state.FailedVersion)
	}
	if state.FailureCount != 1 {
		t.Fatalf("FailureCount = %d, want 1", state.FailureCount)
	}
	if state.LastError == nil || state.LastError.Message != "invalid cluster configuration" {
		t.Fatalf("error detail not recorded: %+v", state.LastError)
	}

	duplicateResult := applyRequest(t, engine, connectionID, xds.DeltaRequest{
		Type:  xds.TypeCDS,
		Nonce: firstResponse.Nonce,
	})
	if !duplicateResult.StaleNonce || duplicateResult.ACK || duplicateResult.NACK {
		t.Fatalf("resolved nonce replay must be ignored as stale: %+v", duplicateResult)
	}

	clock.Advance(time.Hour)
	if batch := mustFlush(t, engine, connectionID); batch != nil {
		t.Fatalf("unchanged NACKed version must not be retried, got %+v", batch)
	}

	mustPut(t, engine, xds.Resource{
		Type:    xds.TypeCDS,
		Name:    "c1",
		Version: "c1-v2",
		Content: []byte("cluster-v2"),
	})
	if batch := mustFlush(t, engine, connectionID); batch != nil {
		t.Fatalf("retry must wait for backoff, got batch %+v", batch)
	}
	snapshot = mustSnapshot(t, engine, connectionID)
	state = snapshotState(t, snapshot, xds.TypeCDS, "c1")
	if state.FailureCount != 1 || state.RetryDelay != 10*time.Millisecond {
		t.Fatalf("unexpected retry state: count=%d delay=%s", state.FailureCount, state.RetryDelay)
	}
	if remaining := state.RetryNotBefore.Sub(clock.Now()); remaining != 10*time.Millisecond {
		t.Fatalf("backoff remaining = %s, want 10ms", remaining)
	}

	clock.Advance(9 * time.Millisecond)
	if batch := mustFlush(t, engine, connectionID); batch != nil {
		t.Fatalf("retry before backoff deadline must be suppressed")
	}
	clock.Advance(time.Millisecond)
	secondBatch := mustFlush(t, engine, connectionID)
	secondResponse := secondBatch.Response(xds.TypeCDS)
	if secondResponse == nil || secondResponse.Resources[0].Version != "c1-v2" {
		t.Fatalf("expected c1-v2 retry after backoff: %+v", secondResponse)
	}
	if secondResponse.Nonce == firstResponse.Nonce {
		t.Fatal("retry must use a fresh nonce queue entry")
	}

	nackResponse(t, engine, connectionID, secondResponse, &xds.ErrorDetail{
		Code:    13,
		Message: "second rejection",
	})
	mustPut(t, engine, xds.Resource{
		Type:    xds.TypeCDS,
		Name:    "c1",
		Version: "c1-v3",
		Content: []byte("cluster-v3"),
	})
	if batch := mustFlush(t, engine, connectionID); batch != nil {
		t.Fatalf("second retry must wait for escalated backoff")
	}
	snapshot = mustSnapshot(t, engine, connectionID)
	state = snapshotState(t, snapshot, xds.TypeCDS, "c1")
	if state.FailureCount != 2 || state.RetryDelay != 20*time.Millisecond {
		t.Fatalf("expected escalated 20ms backoff, got count=%d delay=%s", state.FailureCount, state.RetryDelay)
	}
	if remaining := state.RetryNotBefore.Sub(clock.Now()); remaining != 20*time.Millisecond {
		t.Fatalf("escalated backoff remaining = %s, want 20ms", remaining)
	}

	clock.Advance(19 * time.Millisecond)
	if batch := mustFlush(t, engine, connectionID); batch != nil {
		t.Fatal("retry before escalated deadline must be suppressed")
	}
	clock.Advance(time.Millisecond)
	thirdBatch := mustFlush(t, engine, connectionID)
	thirdResponse := thirdBatch.Response(xds.TypeCDS)
	if thirdResponse == nil || thirdResponse.Resources[0].Version != "c1-v3" {
		t.Fatalf("expected c1-v3 retry, got %+v", thirdResponse)
	}
	ackResponse(t, engine, connectionID, thirdResponse)

	snapshot = mustSnapshot(t, engine, connectionID)
	state = snapshotState(t, snapshot, xds.TypeCDS, "c1")
	if state.AckedVersion != "c1-v3" || state.FailureCount != 0 || state.LastError != nil {
		t.Fatalf("successful ACK must clear NACK state: %+v", state)
	}
}

func TestNACKDependencyChangeBackoff(t *testing.T) {
	clock := xds.NewFakeClock(time.Date(2026, 2, 3, 4, 5, 6, 0, time.UTC))
	engine := testEngine(t, clock)
	connectionID := "nack-dependency-agent"
	mustConnect(t, engine, connectionID, "node-nack-dependency")

	mustPut(t, engine, xds.Resource{
		Type:    xds.TypeEDS,
		Name:    "e1",
		Version: "e1-v1",
		Content: []byte("endpoints-v1"),
	})
	mustPut(t, engine, xds.Resource{
		Type:    xds.TypeCDS,
		Name:    "c1",
		Version: "c1-v1",
		Content: []byte("cluster-v1"),
		Dependencies: []xds.Dependency{{
			Ref: xds.Ref{Type: xds.TypeEDS, Name: "e1"},
		}},
	})
	applyRequest(t, engine, connectionID, xds.DeltaRequest{
		Type:      xds.TypeCDS,
		Subscribe: []string{"c1"},
	})
	firstBatch := mustFlush(t, engine, connectionID)
	cdsResponse := firstBatch.Response(xds.TypeCDS)
	edsResponse := firstBatch.Response(xds.TypeEDS)
	if cdsResponse == nil || edsResponse == nil {
		t.Fatalf("dependency closure should be batched: cds=%+v eds=%+v", cdsResponse, edsResponse)
	}
	ackResponse(t, engine, connectionID, edsResponse)
	nackResponse(t, engine, connectionID, cdsResponse, &xds.ErrorDetail{
		Code:    3,
		Message: "cluster dependency rejected",
	})

	if batch := mustFlush(t, engine, connectionID); batch != nil {
		t.Fatalf("unchanged dependency graph must not retry NACKed CDS: %+v", batch)
	}

	mustPut(t, engine, xds.Resource{
		Type:    xds.TypeEDS,
		Name:    "e1",
		Version: "e1-v2",
		Content: []byte("endpoints-v2"),
	})
	dependencyBatch := mustFlush(t, engine, connectionID)
	edsUpdate := dependencyBatch.Response(xds.TypeEDS)
	if edsUpdate == nil || len(edsUpdate.Resources) != 1 || edsUpdate.Resources[0].Version != "e1-v2" {
		t.Fatalf("expected EDS v2 update, got %+v", edsUpdate)
	}
	if dependencyBatch.Response(xds.TypeCDS) != nil {
		t.Fatal("NACKed CDS must wait for dependency-change backoff before retry")
	}
	ackResponse(t, engine, connectionID, edsUpdate)

	snapshot := mustSnapshot(t, engine, connectionID)
	state := snapshotState(t, snapshot, xds.TypeCDS, "c1")
	if state.FailureCount != 1 || state.RetryDelay != 10*time.Millisecond {
		t.Fatalf("dependency change should schedule one-attempt backoff: %+v", state)
	}
	if remaining := state.RetryNotBefore.Sub(clock.Now()); remaining != 10*time.Millisecond {
		t.Fatalf("dependency retry remaining = %s, want 10ms", remaining)
	}

	clock.Advance(10 * time.Millisecond)
	retryBatch := mustFlush(t, engine, connectionID)
	cdsRetry := retryBatch.Response(xds.TypeCDS)
	if cdsRetry == nil || len(cdsRetry.Resources) != 1 {
		t.Fatalf("expected CDS dependency-change retry, got %+v", retryBatch)
	}
	if cdsRetry.Resources[0].Version != "c1-v1" {
		t.Fatalf("CDS own version should remain c1-v1 after dependency-only change, got %q", cdsRetry.Resources[0].Version)
	}
	ackResponse(t, engine, connectionID, cdsRetry)

	snapshot = mustSnapshot(t, engine, connectionID)
	state = snapshotState(t, snapshot, xds.TypeCDS, "c1")
	if state.AckedVersion != "c1-v1" || state.FailureCount != 0 {
		t.Fatalf("dependency retry should be ACKed and clear failures: %+v", state)
	}
}

func TestThousandProxyDeltaFanoutConsistency(t *testing.T) {
	const agentCount = 1000
	engine := testEngine(t, nil)
	putChain(t, engine, "v1")

	ids := make([]string, agentCount)
	batches := make([]*xds.Batch, agentCount)
	firstNonces := make([]map[xds.ResourceType]string, agentCount)

	for i := 0; i < agentCount; i++ {
		ids[i] = fmt.Sprintf("agent-%04d", i)
		mustConnect(t, engine, ids[i], fmt.Sprintf("node-%04d", i))
		subscribeChain(t, engine, ids[i])
	}

	results := engine.FlushAll()
	if len(results) != agentCount {
		t.Fatalf("FlushAll returned %d results, want %d", len(results), agentCount)
	}
	globalNonces := make(map[string]struct{}, agentCount*len(chainTypes))
	for i, result := range results {
		if result.ConnectionID != ids[i] {
			t.Fatalf("result order/ID mismatch at %d: %q", i, result.ConnectionID)
		}
		if result.Err != nil {
			t.Fatalf("agent %s flush failed: %v", ids[i], result.Err)
		}
		batch := result.Batch
		batches[i] = batch
		requireChainBatch(t, batch, "v1")
		firstNonces[i] = make(map[xds.ResourceType]string, len(chainTypes))
		for _, typ := range chainTypes {
			nonce := batch.Response(typ).Nonce
			if _, duplicate := globalNonces[nonce]; duplicate {
				t.Fatalf("duplicate nonce %q across connections", nonce)
			}
			globalNonces[nonce] = struct{}{}
			firstNonces[i][typ] = nonce
			snapshot := mustSnapshot(t, engine, ids[i])
			if snapshot.CurrentNonces[typ] != nonce {
				t.Fatalf("agent %s %s current nonce mismatch", ids[i], typ)
			}
		}
	}

	ackAllBatchesConcurrently(t, engine, ids, batches)
	for i, id := range ids {
		snapshot := mustSnapshot(t, engine, id)
		if len(snapshot.CurrentNonces) != 0 {
			t.Fatalf("agent %s still has pending nonces: %+v", id, snapshot.CurrentNonces)
		}
		for _, typ := range chainTypes {
			if got := snapshot.AckedVersion(typ, chainName(typ)); got != chainVersion(typ, "v1") {
				t.Fatalf("agent %s %s acked %q, want %q", id, typ, got, chainVersion(typ, "v1"))
			}
		}
		_ = i
	}

	putChain(t, engine, "v2")
	updateResults := engine.FlushAll()
	if len(updateResults) != agentCount {
		t.Fatalf("incremental FlushAll returned %d results", len(updateResults))
	}
	updateBatches := make([]*xds.Batch, agentCount)
	for i, result := range updateResults {
		if result.Err != nil {
			t.Fatalf("incremental agent %s failed: %v", ids[i], result.Err)
		}
		updateBatches[i] = result.Batch
		requireChainBatch(t, result.Batch, "v2")
		for _, typ := range chainTypes {
			nonce := result.Batch.Response(typ).Nonce
			if nonce == firstNonces[i][typ] {
				t.Fatalf("agent %s %s reused nonce after update", ids[i], typ)
			}
		}
	}
	ackAllBatchesConcurrently(t, engine, ids, updateBatches)

	for _, id := range ids {
		snapshot := mustSnapshot(t, engine, id)
		for _, typ := range chainTypes {
			if got := snapshot.AckedVersion(typ, chainName(typ)); got != chainVersion(typ, "v2") {
				t.Fatalf("agent %s %s final acked %q, want %q", id, typ, got, chainVersion(typ, "v2"))
			}
		}
	}
}

func ackAllBatchesConcurrently(t *testing.T, engine *xds.Engine, ids []string, batches []*xds.Batch) {
	t.Helper()
	var wg sync.WaitGroup
	var mu sync.Mutex
	var failures []string
	for i, batch := range batches {
		wg.Add(1)
		go func(index int, current *xds.Batch) {
			defer wg.Done()
			for _, response := range current.Responses {
				result, err := engine.ApplyRequest(ids[index], xds.DeltaRequest{
					Type:  response.Type,
					Nonce: response.Nonce,
				})
				if err != nil {
					mu.Lock()
					failures = append(failures, fmt.Sprintf("%s %s: %v", ids[index], response.Type, err))
					mu.Unlock()
					continue
				}
				if !result.ACK {
					mu.Lock()
					failures = append(failures, fmt.Sprintf("%s %s stale=%v nack=%v", ids[index], response.Type, result.StaleNonce, result.NACK))
					mu.Unlock()
				}
			}
		}(i, batch)
	}
	wg.Wait()
	if len(failures) > 0 {
		t.Fatalf("concurrent ACK failures:\n%s", strings.Join(failures, "\n"))
	}
}

func TestConcurrentDeltaRace(t *testing.T) {
	engine := xds.NewEngine()
	const agentCount = 128
	const resourceCount = 8

	for j := 0; j < resourceCount; j++ {
		mustPut(t, engine, xds.Resource{
			Type:    xds.TypeLDS,
			Name:    fmt.Sprintf("ld-%02d", j),
			Version: "v0",
			Content: []byte("listener-v0"),
		})
	}

	ids := make([]string, agentCount)
	for i := 0; i < agentCount; i++ {
		ids[i] = fmt.Sprintf("race-agent-%03d", i)
		mustConnect(t, engine, ids[i], fmt.Sprintf("race-node-%03d", i))
		applyRequest(t, engine, ids[i], xds.DeltaRequest{
			Type:      xds.TypeLDS,
			Subscribe: []string{xds.WildcardName},
		})
	}

	var wg sync.WaitGroup
	var mu sync.Mutex
	var failures []string
	recordFailure := func(format string, args ...any) {
		mu.Lock()
		failures = append(failures, fmt.Sprintf(format, args...))
		mu.Unlock()
	}

	wg.Add(1)
	go func() {
		defer wg.Done()
		for version := 1; version <= 24; version++ {
			for j := 0; j < resourceCount; j++ {
				resource := xds.Resource{
					Type:    xds.TypeLDS,
					Name:    fmt.Sprintf("ld-%02d", j),
					Version: fmt.Sprintf("v%d", version),
					Content: []byte(fmt.Sprintf("listener-v%d-%d", version, j)),
				}
				if _, err := engine.Graph().Put(resource); err != nil {
					recordFailure("graph put %s: %v", resource.Name, err)
					return
				}
			}
		}
	}()

	for _, id := range ids {
		wg.Add(1)
		go func(connectionID string) {
			defer wg.Done()
			for iteration := 0; iteration < 12; iteration++ {
				batch, err := engine.Flush(connectionID)
				if err != nil {
					recordFailure("%s flush: %v", connectionID, err)
					return
				}
				if batch == nil {
					continue
				}
				for _, response := range batch.Responses {
					result, err := engine.ApplyRequest(connectionID, xds.DeltaRequest{
						Type:  response.Type,
						Nonce: response.Nonce,
					})
					if err != nil {
						recordFailure("%s ack: %v", connectionID, err)
						return
					}
					if !result.ACK {
						recordFailure("%s unexpected ack result stale=%v nack=%v", connectionID, result.StaleNonce, result.NACK)
						return
					}
				}
			}
		}(id)
	}

	for reader := 0; reader < 4; reader++ {
		wg.Add(1)
		go func(readerID int) {
			defer wg.Done()
			for iteration := 0; iteration < 100; iteration++ {
				connectionID := ids[(readerID*17+iteration)%agentCount]
				if _, ok := engine.SnapshotConnection(connectionID); !ok {
					recordFailure("snapshot missing %s", connectionID)
					return
				}
			}
		}(reader)
	}

	wg.Wait()
	if len(failures) > 0 {
		t.Fatalf("concurrent race workload failures:\n%s", strings.Join(failures, "\n"))
	}
}
