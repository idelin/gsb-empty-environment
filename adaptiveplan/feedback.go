package adaptiveplan

import "time"

// RuntimeSample is one observed execution of a cached plan slot.
type RuntimeSample struct {
	At                   time.Time
	EstimatedScannedRows int64
	ActualScannedRows    int64
	ReturnedRows         int64
	Cost                 float64
	Duration             time.Duration
	DeviationRatio       float64
}

// Feedback aggregates runtime cardinality feedback for one plan slot.
type Feedback struct {
	Samples                   []RuntimeSample
	Runs                      int64
	TotalEstimatedScannedRows int64
	TotalActualScannedRows    int64
	EWMAActualScanned         float64
	EWMADeviationRatio        float64
	LastEstimatedScannedRows  int64
	LastActualScannedRows     int64
	LastDeviationRatio        float64
	LastCost                  float64
	Degraded                  bool
	DegradationGeneration     uint64
	UpdatedAt                 time.Time
}

const feedbackEWMAAlpha = 0.4

// Observe records a sample and updates cumulative and EWMA cardinality.
func (f *Feedback) Observe(sample RuntimeSample, maxSamples int) {
	f.Runs++
	f.Samples = append(f.Samples, sample)
	if maxSamples > 0 && len(f.Samples) > maxSamples {
		f.Samples = f.Samples[len(f.Samples)-maxSamples:]
	}

	f.TotalEstimatedScannedRows += sample.EstimatedScannedRows
	f.TotalActualScannedRows += sample.ActualScannedRows

	if f.Runs == 1 {
		f.EWMAActualScanned = float64(sample.ActualScannedRows)
		f.EWMADeviationRatio = sample.DeviationRatio
	} else {
		f.EWMAActualScanned = (1-feedbackEWMAAlpha)*f.EWMAActualScanned +
			feedbackEWMAAlpha*float64(sample.ActualScannedRows)
		f.EWMADeviationRatio = (1-feedbackEWMAAlpha)*f.EWMADeviationRatio +
			feedbackEWMAAlpha*sample.DeviationRatio
	}

	f.LastEstimatedScannedRows = sample.EstimatedScannedRows
	f.LastActualScannedRows = sample.ActualScannedRows
	f.LastDeviationRatio = sample.DeviationRatio
	f.LastCost = sample.Cost
	f.UpdatedAt = sample.At
}

// AverageActualScannedRows returns the cumulative mean actual scan cardinality.
func (f Feedback) AverageActualScannedRows() float64 {
	if f.Runs == 0 {
		return 0
	}
	return float64(f.TotalActualScannedRows) / float64(f.Runs)
}

// RuntimeFeedbackCardinality is the read-only feedback view used by stability
// checks.
type RuntimeFeedbackCardinality struct {
	Runs                     int64
	EstimatedScannedRows     int64
	ActualScannedRowsEWMA    float64
	AverageActualScannedRows float64
	LastDeviationRatio       float64
	EWMADeviationRatio       float64
	Degraded                 bool
}

// Cardinality returns the aggregated runtime feedback view.
func (f Feedback) Cardinality() RuntimeFeedbackCardinality {
	return RuntimeFeedbackCardinality{
		Runs:                     f.Runs,
		EstimatedScannedRows:     f.LastEstimatedScannedRows,
		ActualScannedRowsEWMA:    f.EWMAActualScanned,
		AverageActualScannedRows: f.AverageActualScannedRows(),
		LastDeviationRatio:       f.LastDeviationRatio,
		EWMADeviationRatio:       f.EWMADeviationRatio,
		Degraded:                 f.Degraded,
	}
}

// MemoryBytes estimates retained feedback memory for quota accounting.
func (f Feedback) MemoryBytes() int64 {
	return int64(64 + len(f.Samples)*96)
}
