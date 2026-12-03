package adaptiveplan

import (
	"math"
	"time"
)

// PlanKind is the physical plan class selected for a bucket.
type PlanKind string

const (
	PlanIndexNestedLoop PlanKind = "index_nested_loop"
	PlanIndexScan       PlanKind = "index_scan"
	PlanHashJoin        PlanKind = "hash_join"
	PlanFullScan        PlanKind = "full_scan"
)

// Plan is an immutable cached physical plan descriptor.
type Plan struct {
	Key                  string
	StatementKey         string
	Table                string
	Bucket               SelectivityBucket
	Kind                 PlanKind
	IndexName            string
	Selectivity          SelectivityRange
	EstimatedRows        int64
	EstimatedScannedRows int64
	EstimatedCost        float64
	EstimatedBytes       int64
	CreatedGeneration    uint64
	CreatedAt            time.Time
}

// MemoryBytes estimates the plan's retained memory for LRU accounting.
func (p Plan) MemoryBytes() int64 {
	return int64(128 +
		len(p.Key) +
		len(p.StatementKey) +
		len(p.Table) +
		len(p.Bucket) +
		len(p.Kind) +
		len(p.IndexName))
}

// PlanRequest is passed to a Planner.
type PlanRequest struct {
	Statement  Statement
	Bindings   Bindings
	Estimate   SelectivityRange
	Bucket     SelectivityBucket
	TableRows  int64
	Generation uint64
	Now        time.Time
}

// Planner chooses a physical plan for one selectivity bucket.
type Planner interface {
	Plan(request PlanRequest) (*Plan, error)
}

// PlannerFunc adapts a function to the Planner interface.
type PlannerFunc func(request PlanRequest) (*Plan, error)

// Plan implements Planner.
func (f PlannerFunc) Plan(request PlanRequest) (*Plan, error) {
	return f(request)
}

// DefaultPlanner is a small cost model used by the cache when no custom planner
// is supplied.
type DefaultPlanner struct {
	IndexStartupCost float64
	IndexRowCost     float64
	IndexScanRowCost float64
	ScanStartupCost  float64
	ScanRowCost      float64
	HashStartupCost  float64
	HashRowCost      float64
	BytesPerRow      int64
}

// NewDefaultPlanner returns the standard index/hash/full-scan cost model.
func NewDefaultPlanner() *DefaultPlanner {
	return &DefaultPlanner{
		IndexStartupCost: 10,
		IndexRowCost:     2.5,
		IndexScanRowCost: 0.2,
		ScanStartupCost:  10,
		ScanRowCost:      1,
		HashStartupCost:  100,
		HashRowCost:      0.8,
		BytesPerRow:      64,
	}
}

// Plan selects IndexNestedLoop for low selectivity, IndexScan for medium, and
// HashJoin or FullScan for high selectivity.
func (p *DefaultPlanner) Plan(request PlanRequest) (*Plan, error) {
	if p == nil {
		p = NewDefaultPlanner()
	}
	now := request.Now
	if now.IsZero() {
		now = time.Now()
	}

	totalRows := maxInt64(request.TableRows, 0)
	point := clampUnit(request.Estimate.Point)
	estimatedRows := int64(math.Round(float64(totalRows) * point))
	if totalRows > 0 && point > 0 && estimatedRows == 0 {
		estimatedRows = 1
	}

	plan := &Plan{
		StatementKey:      request.Statement.Key,
		Table:             PrimaryTable(request.Statement),
		Bucket:            request.Bucket,
		Selectivity:       request.Estimate,
		EstimatedRows:     estimatedRows,
		CreatedGeneration: request.Generation,
		CreatedAt:         now,
		IndexName:         defaultIndexName(request.Statement),
	}

	switch request.Bucket {
	case BucketLow:
		plan.Kind = PlanIndexNestedLoop
		plan.EstimatedScannedRows = estimatedRows
		plan.EstimatedCost = p.IndexStartupCost + float64(estimatedRows)*p.IndexRowCost
	case BucketMedium:
		plan.Kind = PlanIndexScan
		plan.EstimatedScannedRows = estimatedRows
		plan.EstimatedCost = p.IndexStartupCost + float64(estimatedRows)*p.IndexScanRowCost
	case BucketHigh:
		if request.Statement.HasJoin || len(request.Statement.Tables) > 1 {
			plan.Kind = PlanHashJoin
			plan.EstimatedScannedRows = totalRows
			plan.EstimatedCost = p.HashStartupCost + float64(totalRows)*p.HashRowCost
		} else {
			plan.Kind = PlanFullScan
			plan.EstimatedScannedRows = totalRows
			plan.EstimatedCost = p.ScanStartupCost + float64(totalRows)*p.ScanRowCost
		}
	default:
		plan.Kind = PlanFullScan
		plan.EstimatedScannedRows = totalRows
		plan.EstimatedCost = p.ScanStartupCost + float64(totalRows)*p.ScanRowCost
	}

	if p.BytesPerRow > 0 {
		plan.EstimatedBytes = plan.EstimatedScannedRows * p.BytesPerRow
	}
	if plan.Key == "" {
		plan.Key = SlotKey(request.Statement.Key, request.Bucket)
	}
	return plan, nil
}

// SlotKey is the stable cache key for a statement/bucket slot.
func SlotKey(statementKey string, bucket SelectivityBucket) string {
	return statementKey + ":bucket:" + string(bucket)
}

// PrimaryTable returns the first referenced table.
func PrimaryTable(statement Statement) string {
	if len(statement.Tables) > 0 {
		return statement.Tables[0]
	}
	if len(statement.Parameters) > 0 {
		return statement.Parameters[0].Table
	}
	return ""
}

func defaultIndexName(statement Statement) string {
	if len(statement.Parameters) > 0 {
		parameter := statement.Parameters[0]
		if parameter.Table != "" && parameter.Column != "" {
			return "idx_" + parameter.Table + "_" + parameter.Column
		}
	}
	if len(statement.Tables) > 0 {
		return "idx_" + statement.Tables[0] + "_primary"
	}
	return "idx_primary"
}
