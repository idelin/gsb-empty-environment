package cassandra

import (
	"context"
	"errors"
	"sort"
	"sync"
	"time"
)

// gatherReads issues initial and hedged reads and returns one deduplicated
// response per replica address. A hedge targets a replica that has not been
// contacted yet, so a slow original and its hedge can never be double
// counted: responses are keyed by address and the first arrival wins.
func (c *Coordinator) gatherReads(ctx context.Context, key string, replicas []string, items []readItem, requiredVotes int) (map[string]readResponse, bool) {
	readCtx, cancel := context.WithTimeout(ctx, c.cfg.ReadTimeout)
	defer cancel()

	var mu sync.Mutex
	state := make(map[string]*readItem, len(replicas))
	responses := make(map[string]readResponse, len(replicas))
	updates := make(chan readResponse, len(replicas)+c.cfg.Hedge.MaxHedges+1)

	issue := func(item readItem) {
		go func() {
			resp, err := c.cfg.Transport.Read(readCtx, item.address, key, item.digest)
			updates <- readResponse{item: item, resp: resp, err: err}
		}()
	}

	for i := range items {
		item := items[i]
		state[item.address] = &item
		issue(item)
	}

	inFlight := len(items)
	hedgesUsed := 0
	var hedgeCh <-chan time.Time
	var hedgeTimer *time.Timer
	if c.cfg.Hedge.HedgeAfter > 0 && c.cfg.Hedge.MaxHedges > 0 {
		hedgeTimer = time.NewTimer(c.cfg.Hedge.HedgeAfter)
		hedgeCh = hedgeTimer.C
		defer hedgeTimer.Stop()
	}

	for inFlight > 0 {
		select {
		case update := <-updates:
			mu.Lock()
			if _, exists := responses[update.item.address]; !exists {
				responses[update.item.address] = update
			}
			inFlight--
			successCount := 0
			for _, seen := range responses {
				if seen.err == nil {
					successCount++
				}
			}
			mu.Unlock()
			// As soon as the read consistency level can be met, return and
			// leave outstanding hedges to run in the background; their
			// responses are dropped on the buffered channel on cancellation.
			if successCount >= requiredVotes {
				cancel()
				return responses, hedgesUsed > 0
			}
		case <-hedgeCh:
			mu.Lock()
			hedgedNow := false
			if hedgesUsed < c.cfg.Hedge.MaxHedges {
				if spare := c.spareReplica(replicas, state); spare != "" {
					item := readItem{address: spare, digest: false, hedged: true}
					state[spare] = &item
					hedgesUsed++
					hedgedNow = true
					inFlight++
					issue(item)
				}
			}
			if hedgedNow && hedgesUsed < c.cfg.Hedge.MaxHedges {
				hedgeTimer.Reset(c.cfg.Hedge.HedgeAfter)
			} else {
				hedgeCh = nil
			}
			mu.Unlock()
		case <-readCtx.Done():
			mu.Lock()
			for address := range state {
				if _, ok := responses[address]; !ok {
					responses[address] = readResponse{
						item: *state[address],
						err:  readCtx.Err(),
					}
				}
			}
			inFlight = 0
			mu.Unlock()
		}
	}

	hedgedAny := false
	for _, update := range responses {
		if update.item.hedged {
			hedgedAny = true
			break
		}
	}
	return responses, hedgedAny
}

func (c *Coordinator) spareReplica(replicas []string, state map[string]*readItem) string {
	for _, address := range replicas {
		if _, contacted := state[address]; !contacted {
			return address
		}
	}
	return ""
}

// Read performs the full Cassandra style read pipeline: digest reads,
// conflict detection, full-data merge on mismatch and a blocking read repair
// that waits for the read consistency level before returning.
func (c *Coordinator) Read(ctx context.Context, cl ConsistencyLevel, key string) (ReadResult, error) {
	req, err := BlockFor(cl, c.cfg.RF, c.cfg.LocalDC)
	if err != nil {
		return ReadResult{}, err
	}
	replicas, err := c.replicas(key)
	if err != nil {
		return ReadResult{}, err
	}
	initialItems := c.contactPlan(replicas, req)

	responses, hedged := c.gatherReads(ctx, key, replicas, initialItems, req.TotalRequired())

	success := successfulAddresses(responses)
	if checkErr := req.Check(c.cfg.Topology, "read", success); checkErr != nil {
		return ReadResult{Key: key, Acks: success, Hedged: hedged}, checkErr
	}

	// The single full data read supplies the baseline digest.
	baselineDigest := uint64(0)
	haveBaseline := false
	for _, update := range responses {
		if update.err == nil && !update.item.digest {
			baselineDigest = update.resp.Row.Digest()
			haveBaseline = true
			break
		}
	}
	if !haveBaseline {
		return ReadResult{Key: key, Acks: success, Hedged: hedged},
			errors.New("cassandra: no full data read completed")
	}
	mismatch := false
	for _, update := range responses {
		if update.err == nil && update.item.digest && update.resp.Digest != baselineDigest {
			mismatch = true
			break
		}
	}

	result := ReadResult{Key: key, Acks: success, Hedged: hedged}

	merged := Row{}
	if !mismatch {
		// Fast path: return the full data read directly.
		for _, update := range responses {
			if update.err == nil && !update.item.digest {
				merged = update.resp.Row.Clone()
				break
			}
		}
		result.Row = merged
		return result, nil
	}

	result.DigestMismatch = true

	// Slow path: pull full data from every replica contacted in phase one and
	// merge with the deterministic LWW tie-break.
	fullItems := make([]readItem, 0, len(responses))
	for address := range responses {
		fullItems = append(fullItems, readItem{address: address, digest: false})
	}
	// The merge phase needs every contacted full response, so pass an
	// unreachable threshold that forces the collector to drain all items.
	fullResponses, _ := c.gatherReads(ctx, key, replicas, fullItems, len(fullItems)+1)

	fullSuccess := make([]string, 0, len(fullResponses))
	for address, update := range fullResponses {
		if update.err != nil {
			continue
		}
		fullSuccess = append(fullSuccess, address)
		merged = MergeRow(merged, update.resp.Row)
	}
	sort.Strings(fullSuccess)
	if checkErr := req.Check(c.cfg.Topology, "read", fullSuccess); checkErr != nil {
		return ReadResult{Key: key, Acks: fullSuccess, DigestMismatch: true, Hedged: hedged}, checkErr
	}

	repaired, repairAcks, repairErr := c.blockingRepair(ctx, req, key, merged, fullResponses)
	result.Repaired = repaired
	result.Row = merged
	if repairErr != nil {
		return result, repairErr
	}
	result.Acks = repairAcks
	return result, nil
}

// blockingRepair writes the minimal per-replica diff and blocks until the
// read consistency level is acknowledged. Replicas already holding the
// merged row count as implicit acknowledgements (CASSANDRA-10726).
func (c *Coordinator) blockingRepair(
	ctx context.Context,
	req AckRequirement,
	key string,
	merged Row,
	fullResponses map[string]readResponse,
) ([]string, []string, error) {
	repairCtx, cancel := context.WithTimeout(ctx, c.cfg.WriteTimeout)
	defer cancel()

	var (
		mu         sync.Mutex
		wg         sync.WaitGroup
		repairAcks []string
		repaired   []string
		inSync     []string
	)

	addresses := make([]string, 0, len(fullResponses))
	for address := range fullResponses {
		addresses = append(addresses, address)
	}
	sort.Strings(addresses)

	for _, address := range addresses {
		update := fullResponses[address]
		if update.err != nil {
			continue
		}
		patch := DiffMutation(key, merged, update.resp.Row)
		if len(patch.Cells) == 0 {
			inSync = append(inSync, address)
			continue
		}
		wg.Add(1)
		go func(address string, patch Mutation) {
			defer wg.Done()
			if err := c.cfg.Transport.Write(repairCtx, address, patch); err != nil {
				return
			}
			mu.Lock()
			repairAcks = append(repairAcks, address)
			repaired = append(repaired, address)
			mu.Unlock()
		}(address, patch)
	}
	wg.Wait()

	repairAcks = append(repairAcks, inSync...)
	sort.Strings(repairAcks)
	sort.Strings(repaired)
	if err := req.Check(c.cfg.Topology, "read repair", repairAcks); err != nil {
		return repaired, append([]string(nil), repairAcks...), err
	}
	return repaired, append([]string(nil), repairAcks...), nil
}
