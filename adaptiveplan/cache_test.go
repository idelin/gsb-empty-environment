package adaptiveplan

import (
	"errors"
	"fmt"
	"math"
	"sync"
	"testing"
	"time"
)

func skewedOrdersHistogram() *ColumnHistogram {
	return &ColumnHistogram{
		Table:     "orders",
		Column:    "status",
		TotalRows: 1_000_000,
		MCVs: []MCVEntry{
			{Value: "hot", Rows: 900_000, Selectivity: 0.90},
			{Value: "cold", Rows: 1_000, Selectivity: 0.001},
		},
		Buckets: []EquiHeightBucket{
			{
				Lower: "archived-a", Upper: "archived-m", UpperInclusive: true,
				Rows: 49_500, DistinctValues: 495,
			},
			{
				Lower: "archived-n", Upper: "archived-z", UpperInclusive: true,
				Rows: 49_500, DistinctValues: 495,
			},
		},
	}
}

func ordersStatement() Statement {
	return Statement{
		Key:         "orders_status_lookup",
		Fingerprint: "SELECT * FROM orders WHERE status = ?",
		Tables:      []string{"orders"},
		Parameters: []ParameterSpec{
			{Name: "status", Table: "orders", Column: "status", Operator: OpEqual},
		},
	}
}

func routeStatus(t *testing.T, cache *Cache, statement Statement, status string) *RouteDecision {
	t.Helper()
	return routeBinding(t, cache, statement, "status", status)
}

func routeBinding(t *testing.T, cache *Cache, statement Statement, parameterName string, value any) *RouteDecision {
	t.Helper()
	decision, err := cache.Route(statement, Bindings{parameterName: value})
	if err != nil {
		t.Fatalf("Route(%s=%v) returned error: %v", parameterName, value, err)
	}
	return decision
}

func observeDecision(t *testing.T, cache *Cache, decision *RouteDecision, actualScanned int64, cost float64) *DegradationDecision {
	t.Helper()
	result, err := cache.Observe(ExecutionReport{
		PlanKey:              decision.SlotKey,
		EstimatedScannedRows: decision.Plan.EstimatedScannedRows,
		ActualScannedRows:    actualScanned,
		ReturnedRows:         actualScanned,
		Cost:                 cost,
	})
	if err != nil {
		t.Fatalf("Observe(%s) returned error: %v", decision.SlotKey, err)
	}
	return result
}

func assertFloatApprox(t *testing.T, name string, got, want, tolerance float64) {
	t.Helper()
	if math.Abs(got-want) > tolerance {
		t.Fatalf("%s = %.6f, want %.6f +/- %.6f", name, got, want, tolerance)
	}
}

func TestHistogramMCVAndEquiHeightIntervals(t *testing.T) {
	histogram := skewedOrdersHistogram()

	cold := histogram.Estimate("cold")
	assertFloatApprox(t, "cold point selectivity", cold.Point, 0.001, 1e-9)
	if cold.High > DefaultConfig().LowSelectivityThreshold {
		t.Fatalf("cold interval high %.6f exceeds low bucket threshold", cold.High)
	}

	hot := histogram.Estimate("hot")
	assertFloatApprox(t, "hot point selectivity", hot.Point, 0.9, 1e-9)
	if hot.Low <= DefaultConfig().HighSelectivityThreshold {
		t.Fatalf("hot interval low %.6f does not enter high bucket", hot.Low)
	}

	if skew := HistogramSkewRatio(histogram); skew < 100 {
		t.Fatalf("histogram skew = %.1f, want at least 100x", skew)
	}
}

func TestPlanStabilityCheckCombinesIntervalAndFeedback(t *testing.T) {
	cfg := DefaultConfig()
	stable := CheckPlanStability(StabilityInput{
		Range:     SelectivityRange{Point: 0.001, Low: 0.0009, High: 0.0011},
		TableRows: 1_000_000,
		Config:    cfg,
	})
	if !stable.PlanStable || stable.RouteBucket != BucketLow {
		t.Fatalf("cold interval report = stable:%v bucket:%s reasons:%v",
			stable.PlanStable, stable.RouteBucket, stable.Reasons)
	}

	feedback := &Feedback{}
	feedback.Observe(RuntimeSample{
		EstimatedScannedRows: 1_000,
		ActualScannedRows:    900_000,
		DeviationRatio:       900,
	}, 16)
	unstable := CheckPlanStability(StabilityInput{
		Range:     SelectivityRange{Point: 0.001, Low: 0.0009, High: 0.0011},
		TableRows: 1_000_000,
		Feedback:  feedback,
		Config:    cfg,
	})
	if unstable.PlanStable {
		t.Fatal("runtime feedback with 900x deviation must be unstable")
	}
	if unstable.RouteBucket != BucketHigh {
		t.Fatalf("feedback route bucket = %s, want high", unstable.RouteBucket)
	}
}

func TestHotColdAlternationUsesStableSeparateSlots(t *testing.T) {
	statisticsRegistry := NewStatistics()
	statisticsRegistry.UpdateTableStats("orders", 1_000_000, skewedOrdersHistogram())

	cfg := DefaultConfig()
	cfg.SafeFallbackCostLimit = 1_500_000
	cache := NewCache(statisticsRegistry, cfg)
	statement := ordersStatement()

	var adaptiveCost float64
	var naiveParameterSniffingCost float64
	const rounds = 6

	for round := 0; round < rounds; round++ {
		cold := routeStatus(t, cache, statement, "cold")
		if cold.SelectedBucket != BucketLow || cold.Plan.Kind != PlanIndexNestedLoop {
			t.Fatalf("round %d cold route = bucket %s plan %s", round, cold.SelectedBucket, cold.Plan.Kind)
		}
		coldActualRows := int64(1_000)
		coldCost := 10 + float64(coldActualRows)*2.5
		if decision := observeDecision(t, cache, cold, coldActualRows, coldCost); decision.Recorded {
			t.Fatalf("round %d cold execution unexpectedly invalidated: %+v", round, decision)
		}
		adaptiveCost += coldCost

		hot := routeStatus(t, cache, statement, "hot")
		if hot.SelectedBucket != BucketHigh || hot.Plan.Kind != PlanFullScan {
			t.Fatalf("round %d hot route = bucket %s plan %s", round, hot.SelectedBucket, hot.Plan.Kind)
		}
		hotActualRows := int64(1_000_000)
		hotCost := 10 + float64(hotActualRows)*1.0
		if decision := observeDecision(t, cache, hot, hotActualRows, hotCost); decision.Recorded {
			t.Fatalf("round %d hot execution unexpectedly invalidated: %+v", round, decision)
		}
		adaptiveCost += hotCost

		// Baseline trap: the first cold Index Nested Loop slot is reused for
		// the 900k-row hot value and pays random index/table lookup cost.
		naiveParameterSniffingCost += 10 + float64(900_000)*2.5
	}

	coldAgain := routeStatus(t, cache, statement, "cold")
	if !coldAgain.CacheHit || coldAgain.SlotKey != SlotKey(statement.Key, BucketLow) {
		t.Fatalf("cold repeat did not hit low slot: %+v", coldAgain)
	}
	hotAgain := routeStatus(t, cache, statement, "hot")
	if !hotAgain.CacheHit || hotAgain.SlotKey != SlotKey(statement.Key, BucketHigh) {
		t.Fatalf("hot repeat did not hit high slot: %+v", hotAgain)
	}

	snapshot := cache.Snapshot()
	if snapshot.SlotCount != 2 {
		t.Fatalf("slot count = %d, want 2 coexisting bucket slots", snapshot.SlotCount)
	}
	if len(snapshot.Invalidations) != 0 {
		t.Fatalf("accurate hot/cold feedback produced invalidations: %+v", snapshot.Invalidations)
	}
	if adaptiveCost >= naiveParameterSniffingCost {
		t.Fatalf("adaptive cost %.0f is not lower than sniffing trap cost %.0f",
			adaptiveCost, naiveParameterSniffingCost)
	}
	if adaptiveCost*2 >= naiveParameterSniffingCost {
		t.Fatalf("adaptive cost %.0f is not at least 2x better than trap cost %.0f",
			adaptiveCost, naiveParameterSniffingCost)
	}
}

func TestFeedbackDegradationSwitchesRouteAndStatsEventEvicts(t *testing.T) {
	statisticsRegistry := NewStatistics()
	staleHistogram := &ColumnHistogram{
		Table:     "users",
		Column:    "level",
		TotalRows: 1_000_000,
		MCVs: []MCVEntry{
			{Value: "epoch", Rows: 1_000, Selectivity: 0.001},
		},
	}
	statisticsRegistry.UpdateTableStats("users", 1_000_000, staleHistogram)

	cfg := DefaultConfig()
	cfg.DeviationRatioThreshold = 2
	cfg.SafeFallbackCostLimit = 1_500_000
	cache := NewCache(statisticsRegistry, cfg)
	statement := Statement{
		Key:    "user_level_lookup",
		Tables: []string{"users"},
		Parameters: []ParameterSpec{
			{Name: "level", Table: "users", Column: "level", Operator: OpEqual},
		},
	}

	first := routeBinding(t, cache, statement, "level", "epoch")
	if first.SelectedBucket != BucketLow || first.Plan.Kind != PlanIndexNestedLoop {
		t.Fatalf("initial stale route = %s/%s", first.SelectedBucket, first.Plan.Kind)
	}

	degraded := observeDecision(t, cache, first, 800_000, 2_000_000)
	if !degraded.Recorded || degraded.Generation != 1 {
		t.Fatalf("degradation decision = %+v, want recorded generation 1", degraded)
	}
	if !degraded.DeviationExceeded || !degraded.CostExceeded {
		t.Fatalf("degradation gates not both satisfied: %+v", degraded)
	}

	oldSlot, ok := cache.InspectSlot(first.SlotKey)
	if !ok {
		t.Fatal("degraded low slot should remain until an invalidation event")
	}
	if !oldSlot.Feedback.Degraded || oldSlot.InvalidationGeneration != 1 {
		t.Fatalf("degraded slot view = %+v", oldSlot)
	}

	switched := routeBinding(t, cache, statement, "level", "epoch")
	if !switched.Fallback || switched.SelectedBucket != BucketHigh || switched.Plan.Kind != PlanFullScan {
		t.Fatalf("feedback switch route = fallback:%v bucket:%s plan:%s",
			switched.Fallback, switched.SelectedBucket, switched.Plan.Kind)
	}
	if switched.SlotKey == first.SlotKey {
		t.Fatal("feedback switch reused degraded low slot")
	}

	goodDecision := observeDecision(t, cache, switched, 1_000_000, switched.Plan.EstimatedCost)
	if goodDecision.Recorded {
		t.Fatalf("corrected high plan should not invalidate: %+v", goodDecision)
	}

	stableRepeat := routeBinding(t, cache, statement, "level", "epoch")
	if !stableRepeat.CacheHit || stableRepeat.SlotKey != switched.SlotKey {
		t.Fatalf("post-switch route did not stay on high slot: %+v", stableRepeat)
	}

	snapshot := cache.Snapshot()
	if len(snapshot.Invalidations) != 1 || snapshot.Invalidations[0].Type != InvalidationRuntimeFeedback {
		t.Fatalf("runtime invalidation audit = %+v", snapshot.Invalidations)
	}

	updatedHistogram := &ColumnHistogram{
		Table:     "users",
		Column:    "level",
		TotalRows: 1_000_000,
		MCVs: []MCVEntry{
			{Value: "epoch", Rows: 800_000, Selectivity: 0.80},
		},
	}
	statisticsRegistry.UpdateTableStats("users", 1_000_000, updatedHistogram)
	eventRecord := cache.HandleEvent(InvalidationEvent{
		Type:   InvalidationStatsUpdated,
		Table:  "users",
		Reason: "ANALYZE users published new histogram",
	})
	if eventRecord.RemovedSlots != 2 || eventRecord.Generation != 2 {
		t.Fatalf("stats event record = %+v, want 2 slots removed at generation 2", eventRecord)
	}
	if _, ok := cache.InspectSlot(first.SlotKey); ok {
		t.Fatal("old low slot survived stats invalidation")
	}
	if _, ok := cache.InspectSlot(switched.SlotKey); ok {
		t.Fatal("old high slot survived stats invalidation")
	}

	repopulated := routeBinding(t, cache, statement, "level", "epoch")
	if repopulated.CacheHit {
		t.Fatal("route after atomic invalidation must create a fresh slot")
	}
	if repopulated.SelectedBucket != BucketHigh || repopulated.Plan.CreatedGeneration != eventRecord.Generation {
		t.Fatalf("repopulated route = bucket:%s generation:%d",
			repopulated.SelectedBucket, repopulated.Plan.CreatedGeneration)
	}
}

func TestHighSelectivityJoinUsesHashPlan(t *testing.T) {
	statisticsRegistry := NewStatistics()
	statisticsRegistry.UpdateTableStats("orders", 1_000_000, skewedOrdersHistogram())
	cache := NewCache(statisticsRegistry, DefaultConfig())

	joinStatement := Statement{
		Key:     "orders_customers_join",
		Tables:  []string{"orders", "customers"},
		HasJoin: true,
		Parameters: []ParameterSpec{
			{Name: "status", Table: "orders", Column: "status", Operator: OpEqual},
		},
	}

	hot := routeStatus(t, cache, joinStatement, "hot")
	if hot.SelectedBucket != BucketHigh {
		t.Fatalf("hot join bucket = %s, want high", hot.SelectedBucket)
	}
	if hot.Plan.Kind != PlanHashJoin {
		t.Fatalf("hot join plan = %s, want %s", hot.Plan.Kind, PlanHashJoin)
	}

	cold := routeStatus(t, cache, joinStatement, "cold")
	if cold.SelectedBucket != BucketLow || cold.Plan.Kind != PlanIndexNestedLoop {
		t.Fatalf("cold join route = %s/%s", cold.SelectedBucket, cold.Plan.Kind)
	}
}

func TestSchemaChangeEvictsOnlyAffectedTable(t *testing.T) {
	statisticsRegistry := NewStatistics()
	statisticsRegistry.UpdateTableStats("orders", 1_000_000, skewedOrdersHistogram())
	statisticsRegistry.AddHistogram(&ColumnHistogram{
		Table: "customers", Column: "region", TotalRows: 100_000,
		MCVs: []MCVEntry{{Value: "east", Rows: 90_000, Selectivity: 0.9}},
	})

	cache := NewCache(statisticsRegistry, DefaultConfig())
	orders := ordersStatement()
	customers := Statement{
		Key:    "customers_by_region",
		Tables: []string{"customers"},
		Parameters: []ParameterSpec{
			{Name: "region", Table: "customers", Column: "region", Operator: OpEqual},
		},
	}

	orderCold := routeStatus(t, cache, orders, "cold")
	customerHot := routeBinding(t, cache, customers, "region", "east")

	record := cache.InvalidateTable("orders", InvalidationSchemaChanged, "ADD COLUMN orders.note")
	if record.RemovedSlots != 1 {
		t.Fatalf("schema event removed %d slots, want 1", record.RemovedSlots)
	}
	if _, ok := cache.InspectSlot(orderCold.SlotKey); ok {
		t.Fatal("orders slot was not evicted by schema event")
	}
	if _, ok := cache.InspectSlot(customerHot.SlotKey); !ok {
		t.Fatal("unrelated customers slot was incorrectly evicted")
	}

	snapshot := cache.Snapshot()
	if snapshot.SlotCount != 1 || snapshot.StatementCount != 1 {
		t.Fatalf("after scoped eviction snapshot = slots:%d statements:%d",
			snapshot.SlotCount, snapshot.StatementCount)
	}

	customerEvent := cache.InvalidateTable("customers", InvalidationSchemaChanged, "DROP INDEX idx_customers_region")
	if customerEvent.RemovedSlots != 1 {
		t.Fatalf("customers event removed %d slots, want 1", customerEvent.RemovedSlots)
	}
	if snapshot := cache.Snapshot(); snapshot.SlotCount != 0 {
		t.Fatalf("final slot count = %d, want 0", snapshot.SlotCount)
	}
}

func TestLRUMemoryQuotaEvictsAndHonorsAccessOrder(t *testing.T) {
	statisticsRegistry := NewStatistics()
	statisticsRegistry.UpdateTableStats("orders", 1_000_000, skewedOrdersHistogram())

	t.Run("oldest evicted", func(t *testing.T) {
		cfg := DefaultConfig()
		cfg.MaxMemoryBytes = 1 << 20
		cache := NewCache(statisticsRegistry, cfg)

		keys := make([]string, 0, 5)
		for i := 0; i < 5; i++ {
			statement := lruStatement(i)
			decision := routeStatus(t, cache, statement, "cold")
			keys = append(keys, decision.SlotKey)
			if i == 0 {
				info, ok := cache.InspectSlot(decision.SlotKey)
				if !ok {
					t.Fatal("first slot missing")
				}
				cache.cfg.MaxMemoryBytes = 2*info.WeightBytes + 1
			}
		}

		snapshot := cache.Snapshot()
		if snapshot.UsedMemoryBytes > snapshot.MaxMemoryBytes {
			t.Fatalf("used bytes %d exceeds quota %d", snapshot.UsedMemoryBytes, snapshot.MaxMemoryBytes)
		}
		if snapshot.Evictions == 0 {
			t.Fatal("memory quota did not trigger LRU eviction")
		}
		if _, ok := cache.InspectSlot(keys[0]); ok {
			t.Fatal("least recently used first slot was retained")
		}
		if _, ok := cache.InspectSlot(keys[4]); !ok {
			t.Fatal("newest slot was evicted")
		}
	})

	t.Run("recent access changes eviction order", func(t *testing.T) {
		cfg := DefaultConfig()
		cfg.MaxMemoryBytes = 1 << 20
		cache := NewCache(statisticsRegistry, cfg)

		first := routeStatus(t, cache, lruStatement(0), "cold")
		info, _ := cache.InspectSlot(first.SlotKey)
		cache.cfg.MaxMemoryBytes = 2*info.WeightBytes + 1

		second := routeStatus(t, cache, lruStatement(1), "cold")
		routeStatus(t, cache, lruStatement(0), "cold")
		third := routeStatus(t, cache, lruStatement(2), "cold")

		if _, ok := cache.InspectSlot(first.SlotKey); !ok {
			t.Fatal("recently accessed first slot should survive")
		}
		if _, ok := cache.InspectSlot(second.SlotKey); ok {
			t.Fatal("stale second slot should be LRU-evicted")
		}
		if _, ok := cache.InspectSlot(third.SlotKey); !ok {
			t.Fatal("new third slot should survive")
		}
	})
}

func lruStatement(index int) Statement {
	return Statement{
		Key:    fmt.Sprintf("lru_statement_%02d", index),
		Tables: []string{"orders"},
		Parameters: []ParameterSpec{
			{Name: "status", Table: "orders", Column: "status", Operator: OpEqual},
		},
	}
}

func TestConcurrentRoutesObservationsAndInvalidation(t *testing.T) {
	statisticsRegistry := NewStatistics()
	statisticsRegistry.UpdateTableStats("orders", 1_000_000, skewedOrdersHistogram())
	cache := NewCache(statisticsRegistry, DefaultConfig())
	statement := ordersStatement()

	var workers sync.WaitGroup
	stop := make(chan struct{})
	for worker := 0; worker < 4; worker++ {
		workers.Add(1)
		go func(workerID int) {
			defer workers.Done()
			for {
				select {
				case <-stop:
					return
				default:
				}

				status := "cold"
				actualRows := int64(1_000)
				if (workerID+time.Now().Nanosecond())%2 == 0 {
					status = "hot"
					actualRows = 1_000_000
				}

				decision, err := cache.Route(statement, Bindings{"status": status})
				if err != nil {
					t.Errorf("concurrent Route error: %v", err)
					return
				}
				_, err = cache.Observe(ExecutionReport{
					PlanKey:              decision.SlotKey,
					EstimatedScannedRows: decision.Plan.EstimatedScannedRows,
					ActualScannedRows:    actualRows,
					Cost:                 decision.Plan.EstimatedCost,
				})
				if err != nil && !errors.Is(err, ErrSlotNotFound) {
					t.Errorf("concurrent Observe error: %v", err)
					return
				}
			}
		}(worker)
	}

	time.Sleep(25 * time.Millisecond)
	record := cache.InvalidateTable("orders", InvalidationSchemaChanged, "concurrent schema event")
	if record.Generation == 0 {
		t.Fatal("invalidation event did not record a generation")
	}
	close(stop)
	workers.Wait()

	snapshot := cache.Snapshot()
	if snapshot.UsedMemoryBytes > snapshot.MaxMemoryBytes {
		t.Fatalf("memory quota violated after concurrency: %d > %d",
			snapshot.UsedMemoryBytes, snapshot.MaxMemoryBytes)
	}
}
