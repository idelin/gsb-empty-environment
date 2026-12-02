package usm

import (
	"sync"
)

// Clock supplies seconds for deterministic tests and production time sources.
type Clock interface {
	NowSeconds() uint32
}

// ManualClock is a deterministic seconds clock.
type ManualClock struct {
	value uint32
	mu    sync.RWMutex
}

func NewManualClock(now uint32) *ManualClock {
	return &ManualClock{value: now}
}

func (c *ManualClock) NowSeconds() uint32 {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return c.value
}

func (c *ManualClock) Set(now uint32) {
	c.mu.Lock()
	c.value = now
	c.mu.Unlock()
}

func (c *ManualClock) Advance(seconds uint32) {
	c.mu.Lock()
	c.value += seconds
	c.mu.Unlock()
}

// Timing is the RFC 3414 engine boot/time pair.
type Timing struct {
	Boots uint32
	Time  uint32
}

// Violation kind values precisely identify a time-window failure.
const (
	ViolationBootsLatched  = "boots_latched"
	ViolationBootsBehind   = "boots_behind"
	ViolationBootsMismatch = "boots_mismatch"
	ViolationClockDrift    = "clock_drift"
	ViolationSyncRollback  = "sync_rollback"
)

// Report is the exact USM statistics report decision and counter snapshot.
type Report struct {
	Kind     string
	OID      string
	Counter  uint64
	EngineID []byte
	Local    Timing
	Received Timing
}

func timeDelta(a, b uint32) uint64 {
	if a >= b {
		return uint64(a) - uint64(b)
	}
	return uint64(b) - uint64(a)
}

// AuthoritativeWindow validates incoming messages at the SNMP agent/control
// plane that owns EngineID, EngineBoots and EngineTime.
type AuthoritativeWindow struct {
	mu                 sync.Mutex
	engineID           []byte
	boots              uint32
	clock              Clock
	notInTimeWindows   uint64
	latestReceivedTime uint32
}

func NewAuthoritativeWindow(engineID []byte, boots uint32, clock Clock) *AuthoritativeWindow {
	if clock == nil {
		clock = NewManualClock(0)
	}
	return &AuthoritativeWindow{
		engineID: append([]byte(nil), engineID...),
		boots:    boots,
		clock:    clock,
	}
}

func (w *AuthoritativeWindow) EngineID() []byte {
	w.mu.Lock()
	defer w.mu.Unlock()
	return append([]byte(nil), w.engineID...)
}

func (w *AuthoritativeWindow) Boots() uint32 {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.boots
}

func (w *AuthoritativeWindow) LatestReceivedTime() uint32 {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.latestReceivedTime
}

func (w *AuthoritativeWindow) Count() uint64 {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.notInTimeWindows
}

func (w *AuthoritativeWindow) Latched() bool {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.boots == MaxEngineBoots
}

func (w *AuthoritativeWindow) Current() Timing {
	w.mu.Lock()
	defer w.mu.Unlock()
	return Timing{Boots: w.boots, Time: w.clock.NowSeconds()}
}

// SetBoots replaces the boot counter. Reconfiguration should normally use
// Reconfigure so replay state is reset.
func (w *AuthoritativeWindow) SetBoots(boots uint32) {
	w.mu.Lock()
	defer w.mu.Unlock()
	w.boots = boots
	w.latestReceivedTime = 0
}

// Reboot increments the persistent engine-boot counter. Incrementing from
// MaxEngineBoots is forbidden because the latch requires reconfiguration.
func (w *AuthoritativeWindow) Reboot() error {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.boots >= MaxEngineBoots {
		return ErrBootsLatched
	}
	w.boots++
	w.latestReceivedTime = 0
	return nil
}

// Reconfigure explicitly clears the maximum-counter latch after administrative
// reconfiguration. A new boot value must be below MaxEngineBoots.
func (w *AuthoritativeWindow) Reconfigure(engineID []byte, boots uint32) error {
	if boots >= MaxEngineBoots {
		return ErrBootsLatched
	}
	w.mu.Lock()
	defer w.mu.Unlock()
	w.engineID = append([]byte(nil), engineID...)
	w.boots = boots
	w.latestReceivedTime = 0
	w.notInTimeWindows = 0
	return nil
}

// Check applies RFC 3414 section 3.2 step 7a. A non-nil Report is returned and
// the usmStatsNotInTimeWindows counter has already been incremented.
func (w *AuthoritativeWindow) Check(received Timing) *Report {
	w.mu.Lock()
	defer w.mu.Unlock()

	local := Timing{Boots: w.boots, Time: w.clock.NowSeconds()}
	report := &Report{
		OID:      OIDUsmStatsNotInTimeWindows,
		EngineID: append([]byte(nil), w.engineID...),
		Local:    local,
		Received: received,
	}

	if w.boots == MaxEngineBoots {
		report.Kind = ViolationBootsLatched
		w.notInTimeWindows++
		report.Counter = w.notInTimeWindows
		return report
	}
	if received.Boots < w.boots {
		report.Kind = ViolationBootsBehind
		w.notInTimeWindows++
		report.Counter = w.notInTimeWindows
		return report
	}
	if received.Boots != w.boots {
		report.Kind = ViolationBootsMismatch
		w.notInTimeWindows++
		report.Counter = w.notInTimeWindows
		return report
	}
	if timeDelta(local.Time, received.Time) > uint64(TimeWindowSeconds) {
		report.Kind = ViolationClockDrift
		w.notInTimeWindows++
		report.Counter = w.notInTimeWindows
		return report
	}
	if received.Time > w.latestReceivedTime {
		w.latestReceivedTime = received.Time
	}
	return nil
}

// NonAuthoritativeSync is the manager-side cache of one authoritative engine.
// It implements RFC 3414 section 3.2 step 7b updates and rollback checks.
type NonAuthoritativeSync struct {
	mu                 sync.Mutex
	engineID           []byte
	clock              Clock
	boots              uint32
	engineTime         uint32
	latestReceivedTime uint32
	syncedAt           uint32
	notInTimeWindows   uint64
}

func NewNonAuthoritativeSync(engineID []byte, clock Clock) *NonAuthoritativeSync {
	if clock == nil {
		clock = NewManualClock(0)
	}
	return &NonAuthoritativeSync{
		engineID: append([]byte(nil), engineID...),
		clock:    clock,
	}
}

func (s *NonAuthoritativeSync) SetEngineID(engineID []byte) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.engineID = append([]byte(nil), engineID...)
}

func (s *NonAuthoritativeSync) Snapshot() Timing {
	s.mu.Lock()
	defer s.mu.Unlock()
	return Timing{Boots: s.boots, Time: s.engineTime}
}

func (s *NonAuthoritativeSync) LatestReceivedTime() uint32 {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.latestReceivedTime
}

func (s *NonAuthoritativeSync) Count() uint64 {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.notInTimeWindows
}

func (s *NonAuthoritativeSync) currentTimeLocked() uint32 {
	now := s.clock.NowSeconds()
	elapsed := uint32(0)
	if now >= s.syncedAt {
		elapsed = now - s.syncedAt
	}
	value := uint64(s.engineTime) + uint64(elapsed)
	if value > uint64(MaxEngineBoots) {
		return MaxEngineBoots
	}
	return uint32(value)
}

// OutgoingTiming returns the timing pair that a non-authoritative engine should
// place in its next authenticated request.
func (s *NonAuthoritativeSync) OutgoingTiming() Timing {
	s.mu.Lock()
	defer s.mu.Unlock()
	return Timing{Boots: s.boots, Time: s.currentTimeLocked()}
}

// ApplyReport incorporates an authoritative report/response timing pair. It
// first advances the cached notion only when the new indicator is newer, then
// evaluates the old-message window condition. A non-nil Report means the
// caller must restart discovery/synchronization.
func (s *NonAuthoritativeSync) ApplyReport(received Timing) *Report {
	s.mu.Lock()
	defer s.mu.Unlock()

	if received.Boots > s.boots ||
		(received.Boots == s.boots && received.Time > s.latestReceivedTime) {
		s.boots = received.Boots
		s.engineTime = received.Time
		s.latestReceivedTime = received.Time
		s.syncedAt = s.clock.NowSeconds()
	}

	local := Timing{Boots: s.boots, Time: s.currentTimeLocked()}
	report := &Report{
		OID:      OIDUsmStatsNotInTimeWindows,
		EngineID: append([]byte(nil), s.engineID...),
		Local:    local,
		Received: received,
	}

	if s.boots == MaxEngineBoots {
		report.Kind = ViolationBootsLatched
		s.notInTimeWindows++
		report.Counter = s.notInTimeWindows
		return report
	}
	if received.Boots < s.boots {
		report.Kind = ViolationBootsBehind
		s.notInTimeWindows++
		report.Counter = s.notInTimeWindows
		return report
	}
	if received.Boots == s.boots &&
		local.Time > received.Time &&
		local.Time-received.Time > TimeWindowSeconds {
		report.Kind = ViolationClockDrift
		s.notInTimeWindows++
		report.Counter = s.notInTimeWindows
		return report
	}
	return nil
}
