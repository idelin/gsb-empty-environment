package canary

import "time"

// Sample is one observed request attributed to a comparison cohort.
type Sample struct {
	Group   Group
	Latency float64
	IsError bool
	// Custom carries named observations for CustomDistributionMetric.
	Custom map[string]float64
}

// WindowDecision is the aggregate verdict of one analysis window.
type WindowDecision int

const (
	// WindowPass means every metric passed and the stage may promote.
	WindowPass WindowDecision = iota
	// WindowFail means a guardrail or a soft-limit/composite rule failed.
	WindowFail
	// WindowInsufficient means sample or duration gates are not met yet.
	WindowInsufficient
)

func (d WindowDecision) String() string {
	switch d {
	case WindowPass:
		return "pass"
	case WindowFail:
		return "fail"
	default:
		return "insufficient"
	}
}

// Verdict is the per-metric test outcome for a window.
type Verdict struct {
	MetricName string
	Kind       MetricKind
	Hard       bool
	Pass       bool
	// Insufficient marks metrics that could not be tested due to empty
	// cohorts; such a window can never pass.
	Insufficient bool
	Exact        bool
	// Alpha is the significance threshold and P the one-sided p-value.
	Alpha float64
	P     float64
	// Stat is Z for proportion/normal tests and U for exact MWU tests.
	Stat float64
	// Effect is canary minus baseline on the natural metric scale.
	Effect    float64
	NBaseline int
	NCanary   int
	Reason    string
}

// AnalysisReport captures everything decided at one window boundary.
type AnalysisReport struct {
	StageIndex  int
	WindowIndex int
	At          time.Time
	Decision    WindowDecision
	Verdicts    []Verdict
	// CompositePassFraction is the total weight of passing soft metrics
	// divided by the total soft-metric weight.
	CompositePassFraction float64
	CompositeRequired     float64
	// HardFailed names the guardrail metric that forced a rollback, if any.
	HardFailed string
	// SoftLimitExceeded names the soft metric whose consecutive-failure
	// limit was reached, if any.
	SoftLimitExceeded string
	// CompositeExceeded is set when the weighted composite failed for the
	// configured number of consecutive windows.
	CompositeExceeded bool
	// InsufficientMetrics lists metrics lacking enough samples.
	InsufficientMetrics []string
}

type metricData struct {
	baselineVals []float64
	canaryVals   []float64
	errorsBase   int
	errorsCan    int
	nBase        int
	nCan         int
}

func buildMetricData(specs []MetricSpec, samples []Sample) map[string]*metricData {
	data := make(map[string]*metricData, len(specs))
	for _, m := range specs {
		data[m.Name] = &metricData{}
	}
	for _, s := range samples {
		for _, m := range specs {
			d := data[m.Name]
			switch m.Kind {
			case ErrorRateMetric:
				if s.Group == Baseline {
					d.nBase++
					if s.IsError {
						d.errorsBase++
					}
				} else {
					d.nCan++
					if s.IsError {
						d.errorsCan++
					}
				}
			case LatencyMetric:
				if s.Group == Baseline {
					d.nBase++
					d.baselineVals = append(d.baselineVals, s.Latency)
				} else {
					d.nCan++
					d.canaryVals = append(d.canaryVals, s.Latency)
				}
			case CustomDistributionMetric:
				v, ok := s.Custom[m.Name]
				if !ok {
					continue
				}
				if s.Group == Baseline {
					d.nBase++
					d.baselineVals = append(d.baselineVals, v)
				} else {
					d.nCan++
					d.canaryVals = append(d.canaryVals, v)
				}
			}
		}
	}
	return data
}

func mean(xs []float64) float64 {
	if len(xs) == 0 {
		return 0
	}
	sum := 0.0
	for _, x := range xs {
		sum += x
	}
	return sum / float64(len(xs))
}

// evaluateMetrics runs the configured tests over the stage's accumulated
// samples. It is a pure function: all stateful consecutive-failure
// accounting lives in the controller, which passes the counters in.
func evaluateMetrics(specs []MetricSpec, samples []Sample) []Verdict {
	data := buildMetricData(specs, samples)
	verdicts := make([]Verdict, 0, len(specs))
	for _, m := range specs {
		d := data[m.Name]
		v := Verdict{MetricName: m.Name, Kind: m.Kind, Hard: m.Hard, Alpha: m.Alpha}
		v.NBaseline, v.NCanary = d.nBase, d.nCan

		if d.nBase == 0 || d.nCan == 0 {
			v.Insufficient = true
			v.Reason = "empty cohort"
			verdicts = append(verdicts, v)
			continue
		}

		switch m.Kind {
		case ErrorRateMetric:
			var pr ProportionResult
			if m.UseExact {
				pr = ExactProportionUpperTail(d.errorsBase, d.nBase, d.errorsCan, d.nCan)
			} else {
				pr = TwoProportionZTest(d.errorsBase, d.nBase, d.errorsCan, d.nCan)
			}
			v.Exact = pr.Exact
			v.P = pr.P
			v.Stat = pr.Z
			v.Effect = pr.PCanary - pr.PBaseline
			v.Pass = pr.P > m.Alpha
			if !v.Pass {
				v.Reason = "canary error rate significantly higher"
			}
		default:
			mw := MannWhitneyUTest(d.baselineVals, d.canaryVals, m.UseExact)
			v.Exact = mw.Exact
			v.P = mw.P
			if mw.Exact {
				v.Stat = mw.UCanary
			} else {
				v.Stat = mw.Z
			}
			v.Effect = mean(d.canaryVals) - mean(d.baselineVals)
			switch {
			case isNaN(mw.P):
				v.Insufficient = true
				v.Reason = "inconclusive test"
			case v.Effect <= m.MaxEffect:
				// Degradation is statistically real but smaller than the
				// configured practical-effect tolerance.
				v.Pass = true
			default:
				v.Pass = mw.P > m.Alpha
				if !v.Pass {
					v.Reason = "canary distribution significantly higher"
				}
			}
		}
		verdicts = append(verdicts, v)
	}
	return verdicts
}

func isNaN(f float64) bool { return f != f }
