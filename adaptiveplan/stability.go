package adaptiveplan

import (
	"fmt"
	"math"
)

// StabilityInput combines histogram interval evidence and optional slot feedback.
type StabilityInput struct {
	Range              SelectivityRange
	TableRows          int64
	Feedback           *Feedback
	HistogramSkewRatio float64
	ObservedBuckets    []SelectivityBucket
	Config             Config
}

// StabilityReport is the Plan Stability Check result.
type StabilityReport struct {
	Estimate             SelectivityRange
	PrimaryBucket        SelectivityBucket
	RouteBucket          SelectivityBucket
	TouchedBuckets       []SelectivityBucket
	StatementSensitive   bool
	PlanStable           bool
	Score                float64
	EffectiveSelectivity float64
	DeviationRatio       float64
	Feedback             RuntimeFeedbackCardinality
	Reasons              []string
}

// CheckPlanStability combines histogram selectivity intervals, histogram skew,
// observed bucket diversity and runtime cardinality feedback.
func CheckPlanStability(input StabilityInput) StabilityReport {
	cfg := input.Config.withDefaults()
	r := NormalizeSelectivityRange(input.Range.Point, input.Range.Low, input.Range.High)

	primary := cfg.BucketForSelectivity(r.Point)
	conservative, touched := cfg.BucketRange(r)
	report := StabilityReport{
		Estimate:             r,
		PrimaryBucket:        primary,
		RouteBucket:          conservative,
		TouchedBuckets:       append([]SelectivityBucket(nil), touched...),
		PlanStable:           true,
		EffectiveSelectivity: r.Point,
		Reasons:              make([]string, 0, 4),
	}

	score := 0.0
	if len(touched) > 1 {
		score += 0.3 * float64(len(touched)-1)
		report.Reasons = append(report.Reasons, fmt.Sprintf(
			"selectivity interval crosses %d routing buckets", len(touched),
		))
	}
	if width := r.High - r.Low; width > 0.05 {
		score += math.Min(0.25, width)
		report.Reasons = append(report.Reasons, "histogram selectivity interval is wide")
	}

	if skew := input.HistogramSkewRatio; skew >= cfg.SensitivityRatio {
		report.StatementSensitive = true
		score += math.Min(0.45, math.Log(skew)/math.Log(1000)*0.45)
		report.Reasons = append(report.Reasons, fmt.Sprintf(
			"histogram value skew is %.1fx", skew,
		))
	}

	if uniqueBuckets := uniqueSelectivityBuckets(input.ObservedBuckets); len(uniqueBuckets) >= 2 {
		report.StatementSensitive = true
		score += 0.35
		report.Reasons = append(report.Reasons, "statement already has plans in multiple selectivity buckets")
	}

	if feedback := input.Feedback; feedback != nil && feedback.Runs >= int64(cfg.MinFeedbackRuns) {
		cardinality := feedback.Cardinality()
		report.Feedback = cardinality

		estimatedRows := float64(feedback.LastEstimatedScannedRows)
		if estimatedRows <= 0 && input.TableRows > 0 {
			estimatedRows = float64(input.TableRows) * r.Point
		}
		actualRows := feedback.EWMAActualScanned
		deviation := deviationRatio(actualRows, estimatedRows)
		report.DeviationRatio = deviation

		if input.TableRows > 0 {
			feedbackSelectivity := actualRows / float64(input.TableRows)
			if feedbackSelectivity > report.EffectiveSelectivity {
				report.EffectiveSelectivity = feedbackSelectivity
			}
		}

		if feedback.Degraded || deviation > cfg.DeviationRatioThreshold {
			report.PlanStable = false
			score += 0.6
			report.EffectiveSelectivity = math.Max(report.EffectiveSelectivity, r.High)
			report.Reasons = append(report.Reasons, fmt.Sprintf(
				"runtime scanned cardinality deviates %.2fx from compile estimate", deviation,
			))
		}
	}

	report.Score = clampUnit(score)
	if report.Score >= 0.5 {
		report.StatementSensitive = true
	}

	routingSelectivity := math.Max(r.High, report.EffectiveSelectivity)
	report.RouteBucket = cfg.BucketForSelectivity(routingSelectivity)
	return report
}

func uniqueSelectivityBuckets(buckets []SelectivityBucket) []SelectivityBucket {
	seen := make(map[SelectivityBucket]struct{}, len(buckets))
	result := make([]SelectivityBucket, 0, len(buckets))
	for _, bucket := range buckets {
		if _, ok := seen[bucket]; ok {
			continue
		}
		seen[bucket] = struct{}{}
		result = append(result, bucket)
	}
	return result
}
