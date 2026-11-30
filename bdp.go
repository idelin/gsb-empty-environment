package h2flow

import (
	"fmt"
	"math"
	"sync"
	"time"
)

// DataDirection identifies the direction of an observed DATA byte.
type DataDirection uint8

const (
	// DirectionSend is DATA sent by the local endpoint.
	DirectionSend DataDirection = iota
	// DirectionReceive is DATA received by the local endpoint.
	DirectionReceive
)

// BDPConfig controls receive-window autotuning. The estimator expands the
// target monotonically from MinWindow toward MaxWindow. Gain is the safety
// multiplier applied to the smoothed bandwidth-delay product, and Smoothing is
// the EWMA alpha in (0,1].
type BDPConfig struct {
	MinWindow                uint32
	MaxWindow                uint32
	InitialWindow            uint32
	Gain                     float64
	Smoothing                float64
	MinWindowLimitedDuration time.Duration
}

// DefaultBDPConfig returns conservative BDP autotuning defaults.
func DefaultBDPConfig() BDPConfig {
	return BDPConfig{
		MinWindow: 64 << 10,
		MaxWindow: 16 << 20,
		Gain:      2.0,
		Smoothing: 0.25,
	}
}

// BDPUpdate is the result of a valid PING/PING ACK sample.
type BDPUpdate struct {
	PreviousWindow uint32
	TargetWindow   uint32
	SampleRTT      time.Duration
	SmoothedRTT    time.Duration
	Bandwidth      float64
	BDP            float64
	SampleBytes    int64
	Changed        bool
}

type pingSample struct {
	sent         time.Time
	bytesBase    int64
	sampled      bool
	limitedEpoch uint64
}

// BDPEstimator estimates bandwidth-delay product from PING RTT samples and
// DATA throughput. Samples are accepted only while the connection has been
// continuously marked window-limited; a PING that starts or finishes outside
// that condition produces no update.
//
// The target window never shrinks. Finishing a transfer therefore does not
// cause a sharp, throughput-damaging reduction in advertised receive credit.
type BDPEstimator struct {
	mu sync.Mutex

	minWindow     int64
	maxWindow     int64
	targetWindow  int64
	gain          float64
	smoothing     float64
	minLimitedFor time.Duration

	windowLimited bool
	limitedSince  time.Time
	limitedEpoch  uint64

	sampledBytes int64
	sentBytes    int64
	recvBytes    int64

	smoothedRTT time.Duration
	smoothedBW  float64

	pings map[uint64]pingSample
}

// NewBDPEstimator creates an estimator. If config is omitted the defaults are
// used. Invalid numeric values are normalized to safe values.
func NewBDPEstimator(configs ...BDPConfig) *BDPEstimator {
	cfg := DefaultBDPConfig()
	if len(configs) > 0 {
		cfg = configs[0]
		if cfg.MinWindow == 0 {
			cfg.MinWindow = DefaultBDPConfig().MinWindow
		}
		if cfg.MaxWindow == 0 {
			cfg.MaxWindow = DefaultBDPConfig().MaxWindow
		}
		if cfg.Gain <= 0 {
			cfg.Gain = DefaultBDPConfig().Gain
		}
		if cfg.Smoothing <= 0 || cfg.Smoothing > 1 {
			cfg.Smoothing = DefaultBDPConfig().Smoothing
		}
	}
	if int64(cfg.MinWindow) > MaxWindowSize {
		cfg.MinWindow = uint32(MaxWindowSize)
	}
	if int64(cfg.MaxWindow) > MaxWindowSize {
		cfg.MaxWindow = uint32(MaxWindowSize)
	}
	if cfg.MaxWindow < cfg.MinWindow {
		cfg.MaxWindow = cfg.MinWindow
	}
	target := int64(cfg.InitialWindow)
	if target < int64(cfg.MinWindow) {
		target = int64(cfg.MinWindow)
	}
	if target > int64(cfg.MaxWindow) {
		target = int64(cfg.MaxWindow)
	}
	return &BDPEstimator{
		minWindow:     int64(cfg.MinWindow),
		maxWindow:     int64(cfg.MaxWindow),
		targetWindow:  target,
		gain:          cfg.Gain,
		smoothing:     cfg.Smoothing,
		minLimitedFor: cfg.MinWindowLimitedDuration,
		pings:         make(map[uint64]pingSample),
	}
}

// SetWindowLimited updates whether the connection is currently constrained by
// a send or receive flow-control window. Samples are valid only while this
// stays true for the whole PING round trip.
func (e *BDPEstimator) SetWindowLimited(limited bool, now time.Time) {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.setWindowLimitedLocked(limited, now)
}

func (e *BDPEstimator) setWindowLimitedLocked(limited bool, now time.Time) {
	if limited == e.windowLimited {
		return
	}
	e.windowLimited = limited
	e.limitedEpoch++
	if limited {
		e.limitedSince = now
	} else {
		e.limitedSince = time.Time{}
	}
}

// ObserveData records DATA throughput. Bytes are accumulated for BDP
// estimation only when windowLimited is true. The direction is retained for
// diagnostics.
func (e *BDPEstimator) ObserveData(direction DataDirection, n int, now time.Time, windowLimited bool) {
	if n < 0 {
		return
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	e.setWindowLimitedLocked(windowLimited, now)
	if !windowLimited {
		return
	}
	e.sampledBytes += int64(n)
	if direction == DirectionSend {
		e.sentBytes += int64(n)
	} else {
		e.recvBytes += int64(n)
	}
}

// ObserveBytes is an alias for ObserveData.
func (e *BDPEstimator) ObserveBytes(direction DataDirection, n int, now time.Time, windowLimited bool) {
	e.ObserveData(direction, n, now, windowLimited)
}

// PingSent records the start of a PING round trip. It returns true when this
// PING can be used for a BDP sample (the connection was continuously
// window-limited when the PING was sent).
func (e *BDPEstimator) PingSent(id uint64, now time.Time) bool {
	e.mu.Lock()
	defer e.mu.Unlock()
	if _, exists := e.pings[id]; exists {
		return false
	}
	sampled := e.windowLimited
	if sampled && e.minLimitedFor > 0 &&
		(e.limitedSince.IsZero() || now.Sub(e.limitedSince) < e.minLimitedFor) {
		sampled = false
	}
	e.pings[id] = pingSample{
		sent:         now,
		bytesBase:    e.sampledBytes,
		sampled:      sampled,
		limitedEpoch: e.limitedEpoch,
	}
	return sampled
}

// StartPing is an alias for PingSent.
func (e *BDPEstimator) StartPing(id uint64, now time.Time) bool {
	return e.PingSent(id, now)
}

// PingAck consumes a PING round trip and, when the sample is valid, updates
// the smoothed RTT and bandwidth and returns a BDPUpdate. The boolean result
// is false for unknown PING ids, non-limited connections, or zero-throughput
// intervals.
func (e *BDPEstimator) PingAck(id uint64, now time.Time) (BDPUpdate, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	sample, ok := e.pings[id]
	if !ok {
		return BDPUpdate{}, false
	}
	delete(e.pings, id)
	if !sample.sampled || !e.windowLimited || sample.limitedEpoch != e.limitedEpoch {
		return BDPUpdate{}, false
	}
	rtt := now.Sub(sample.sent)
	if rtt <= 0 {
		return BDPUpdate{}, false
	}
	bytes := e.sampledBytes - sample.bytesBase
	if bytes <= 0 {
		return BDPUpdate{}, false
	}

	bandwidth := float64(bytes) / rtt.Seconds()
	alpha := e.smoothing
	if e.smoothedRTT == 0 {
		e.smoothedRTT = rtt
	} else {
		e.smoothedRTT = time.Duration((1-alpha)*float64(e.smoothedRTT) + alpha*float64(rtt))
	}
	if e.smoothedBW == 0 {
		e.smoothedBW = bandwidth
	} else {
		e.smoothedBW = (1-alpha)*e.smoothedBW + alpha*bandwidth
	}

	bdp := e.smoothedBW * e.smoothedRTT.Seconds()
	desired := bdp * e.gain
	if desired < float64(e.minWindow) {
		desired = float64(e.minWindow)
	}
	if desired > float64(e.maxWindow) {
		desired = float64(e.maxWindow)
	}
	target := int64(math.Ceil(desired))
	if target < e.targetWindow {
		target = e.targetWindow
	}
	if target > e.maxWindow {
		target = e.maxWindow
	}

	previous := e.targetWindow
	changed := target > previous
	e.targetWindow = target
	return BDPUpdate{
		PreviousWindow: uint32(previous),
		TargetWindow:   uint32(target),
		SampleRTT:      rtt,
		SmoothedRTT:    e.smoothedRTT,
		Bandwidth:      e.smoothedBW,
		BDP:            bdp,
		SampleBytes:    bytes,
		Changed:        changed,
	}, true
}

// OnPingAck is an alias for PingAck.
func (e *BDPEstimator) OnPingAck(id uint64, now time.Time) (BDPUpdate, bool) {
	return e.PingAck(id, now)
}

// TargetWindow returns the current receive-window target.
func (e *BDPEstimator) TargetWindow() uint32 {
	e.mu.Lock()
	defer e.mu.Unlock()
	return uint32(e.targetWindow)
}

// RTT returns the smoothed RTT, or zero before the first valid sample.
func (e *BDPEstimator) RTT() time.Duration {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.smoothedRTT
}

// Bandwidth returns the smoothed throughput in bytes per second.
func (e *BDPEstimator) Bandwidth() float64 {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.smoothedBW
}

// AdjustReceiveWindows synchronizes receiver state with the current target:
// it emits a SETTINGS_INITIAL_WINDOW_SIZE for future streams, a connection
// WINDOW_UPDATE, and per-stream WINDOW_UPDATEs for existing streams. Frames are
// returned in control-frame priority order. Streams are sorted by ID so the
// result is deterministic.
func (e *BDPEstimator) AdjustReceiveWindows(receiver *ReceiveFlowController) ([]Frame, error) {
	if receiver == nil {
		return nil, fmt.Errorf("%w: nil receiver", ErrInvalidArgument)
	}
	e.mu.Lock()
	target := e.targetWindow
	e.mu.Unlock()

	if max := receiver.MaxStreamWindow(); target > max {
		target = max
	}
	if max := receiver.MaxConnectionWindow(); target > max {
		target = max
	}
	if target < 0 {
		target = 0
	}
	targetValue := uint32(target)

	frames := make([]Frame, 0, 2+len(receiver.Streams()))
	if receiver.InitialWindowSize() < targetValue {
		if err := receiver.SetInitialWindowSize(targetValue); err != nil {
			return nil, err
		}
		frames = append(frames, InitialWindowSettings(targetValue))
	}
	if frame, ok, err := receiver.GrowConnectionWindow(targetValue); err != nil {
		return nil, err
	} else if ok {
		frames = append(frames, frame)
	}
	for _, info := range receiver.Streams() {
		if frame, ok, err := receiver.GrowStreamWindow(info.ID, targetValue); err != nil {
			return nil, err
		} else if ok {
			frames = append(frames, frame)
		}
	}
	return frames, nil
}
