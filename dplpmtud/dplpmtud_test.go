package dplpmtud

import (
	"errors"
	"sync"
	"testing"
	"time"
)

// fakeClock is a manually controllable Clock.
type fakeClock struct{ t time.Time }

func (c *fakeClock) Now() time.Time { return c.t }

func (c *fakeClock) advance(d time.Duration) { c.t = c.t.Add(d) }

// fakeSender records every requested probe size.
type fakeSender struct {
	mu    sync.Mutex
	sizes []int
}

func (s *fakeSender) SendProbe(size int) {
	s.mu.Lock()
	s.sizes = append(s.sizes, size)
	s.mu.Unlock()
}

func (s *fakeSender) last() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.sizes[len(s.sizes)-1]
}

func (s *fakeSender) count() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.sizes)
}

// testConfig returns a small, deterministic configuration.
func testConfig(mode SearchMode) Config {
	return Config{
		MinPMTU:         100,
		BasePMTU:        100,
		MaxPMTU:         1000,
		HeaderOverhead:  20,
		MinMPS:          80,
		MaxProbes:       3,
		ProbeTimeout:    time.Second,
		RaiseTimer:      time.Minute,
		ErrorRetryTimer: 5 * time.Second,
		Mode:            mode,
		SearchStep:      100,
	}
}

func newTestMachine(t *testing.T, mode SearchMode) (*Machine, *fakeSender, *fakeClock) {
	t.Helper()
	clock := &fakeClock{t: time.Unix(1_000_000, 0)}
	sender := &fakeSender{}
	m, err := NewMachine(sender, testConfig(mode), WithClock(clock))
	if err != nil {
		t.Fatalf("NewMachine: %v", err)
	}
	return m, sender, clock
}

// failProbes drains the current probe with MaxProbes consecutive timeouts.
func failProbes(m *Machine, clock Clock, sender *fakeSender) {
	for i := 0; i < m.cfg.MaxProbes; i++ {
		clock.(*fakeClock).advance(m.cfg.ProbeTimeout)
		m.Poll()
	}
}

func TestDisabledAndEnableTransitions(t *testing.T) {
	m, sender, _ := newTestMachine(t, SearchBinary)

	if got := m.State(); got != StateDisabled {
		t.Fatalf("initial state = %v, want DISABLED", got)
	}
	if got := m.CurrentPLPMTU(); got != 100 {
		t.Fatalf("disabled PLPMTU = %d, want MinPMTU 100", got)
	}
	if got := m.CurrentMPS(); got != 80 {
		t.Fatalf("disabled MPS = %d, want 80", got)
	}
	if err := m.Enable(); err != nil {
		t.Fatalf("Enable: %v", err)
	}
	if got := m.State(); got != StateBase {
		t.Fatalf("after Enable state = %v, want BASE", got)
	}
	if got := sender.last(); got != 100 {
		t.Fatalf("first probe = %d, want base 100", got)
	}
	if err := m.Enable(); !errors.Is(err, ErrAlreadyEnabled) {
		t.Fatalf("second Enable err = %v, want ErrAlreadyEnabled", err)
	}
}

func TestBinarySearchHappyPathConvergesToMax(t *testing.T) {
	m, sender, _ := newTestMachine(t, SearchBinary)
	if err := m.Enable(); err != nil {
		t.Fatal(err)
	}

	// Base probe acked -> SEARCH.
	m.ProbeAcked(100)
	if got := m.State(); got != StateSearch {
		t.Fatalf("state after base ack = %v, want SEARCH", got)
	}

	// Ack every probe until the range converges to MAX_PLPMTU.
	for i := 0; i < 50 && m.State() == StateSearch; i++ {
		m.ProbeAcked(sender.last())
	}

	if got := m.State(); got != StateSearchComplete {
		t.Fatalf("state = %v, want SEARCH_COMPLETE", got)
	}
	if got := m.ConfirmedPLPMTU(); got != 1000 {
		t.Fatalf("confirmed PLPMTU = %d, want 1000", got)
	}
	if got := m.CurrentPLPMTU(); got != 1000 {
		t.Fatalf("effective PLPMTU = %d, want 1000", got)
	}
	if got := m.CurrentMPS(); got != 980 {
		t.Fatalf("MPS = %d, want 980", got)
	}
	if m.RaiseDeadline().IsZero() {
		t.Fatal("PMTU_RAISE_TIMER not armed in SEARCH_COMPLETE")
	}

	// All five RFC states exist and carry their canonical names.
	names := map[State]string{
		StateDisabled:       "DISABLED",
		StateBase:           "BASE",
		StateSearch:         "SEARCH",
		StateSearchComplete: "SEARCH_COMPLETE",
		StateError:          "ERROR",
	}
	if len(names) != 5 {
		t.Fatalf("expected five named states, got %d", len(names))
	}
}

func TestBinarySearchFindsShrunkPathMTU(t *testing.T) {
	m, sender, _ := newTestMachine(t, SearchBinary)
	if err := m.Enable(); err != nil {
		t.Fatal(err)
	}
	m.ProbeAcked(100) // BASE -> SEARCH

	const pathMTU = 400
	for i := 0; i < 200 && m.State() == StateSearch; i++ {
		size := sender.last()
		if size <= pathMTU {
			m.ProbeAcked(size)
		} else {
			failProbes(m, m.clock, sender)
		}
	}

	if got := m.State(); got != StateSearchComplete {
		t.Fatalf("state = %v, want SEARCH_COMPLETE", got)
	}
	if got := m.ConfirmedPLPMTU(); got != pathMTU {
		t.Fatalf("confirmed = %d, want %d", got, pathMTU)
	}
}

func TestMaxProbesOnlyExhaustionChangesPLPMTU(t *testing.T) {
	m, sender, clock := newTestMachine(t, SearchBinary)
	if err := m.Enable(); err != nil {
		t.Fatal(err)
	}
	m.ProbeAcked(100) // -> SEARCH, first candidate in flight.

	candidate := sender.last()
	// Two timeouts are tolerated: same probe is retransmitted, state unchanged.
	for i := 0; i < m.cfg.MaxProbes-1; i++ {
		clock.advance(m.cfg.ProbeTimeout)
		m.Poll()
		if got := m.State(); got != StateSearch {
			t.Fatalf("state after tolerated loss %d = %v, want SEARCH", i, got)
		}
		if got := sender.last(); got != candidate {
			t.Fatalf("retransmitted probe = %d, want same candidate %d", got, candidate)
		}
	}
	// The final timeout exhausts MAX_PROBES and shrinks the search range.
	clock.advance(m.cfg.ProbeTimeout)
	m.Poll()
	if m.searchHigh >= candidate {
		t.Fatalf("range not tightened after exhaustion: low=%d high=%d candidate=%d",
			m.searchLow, m.searchHigh, candidate)
	}

	// Non-probe data loss must never consume MAX_PROBES: the consecutive
	// failure counter stays at zero and only an in-band black hole probe
	// starts, re-anchored at BASE_PLPMTU.
	m.DataLost()
	if m.probeCount != 0 {
		t.Fatalf("probe counter after DataLost = %d, want 0", m.probeCount)
	}
	if m.searchLow != m.basePMTU {
		t.Fatalf("black hole probe lower bound = %d, want base %d",
			m.searchLow, m.basePMTU)
	}
	if got := m.State(); got != StateSearch {
		t.Fatalf("state after DataLost = %v, want SEARCH (black hole probe)", got)
	}
	if got := m.Snapshot().DataLossEvents; got != 1 {
		t.Fatalf("data loss events = %d, want 1", got)
	}
}

func TestBlackHoleSuddenShrinkRecoversInBand(t *testing.T) {
	m, sender, clock := newTestMachine(t, SearchBinary)
	if err := m.Enable(); err != nil {
		t.Fatal(err)
	}
	m.ProbeAcked(100)
	// Converge at the maximum.
	for i := 0; i < 50 && m.State() == StateSearch; i++ {
		m.ProbeAcked(sender.last())
	}
	if m.ConfirmedPLPMTU() != 1000 {
		t.Fatalf("setup confirmed = %d, want 1000", m.ConfirmedPLPMTU())
	}

	// A middlebox silently shrinks the path to 350 and drops PTB messages.
	const newMTU = 350
	m.DataLost()

	// Effective PLPMTU must fall back to the base immediately; MPS stays at
	// or above the guaranteed floor.
	if got := m.CurrentPLPMTU(); got != 100 {
		t.Fatalf("PLPMTU after black hole signal = %d, want base 100", got)
	}
	if got := m.CurrentMPS(); got < 80 {
		t.Fatalf("MPS = %d below minimum guarantee 80", got)
	}
	if got := m.State(); got != StateSearch {
		t.Fatalf("state = %v, want SEARCH black hole probe", got)
	}

	// In-band probes converge to the new path MTU with no PTB assistance.
	for i := 0; i < 100 && m.State() == StateSearch; i++ {
		size := sender.last()
		if size <= newMTU {
			m.ProbeAcked(size)
		} else {
			failProbes(m, clock, sender)
		}
	}
	if got := m.State(); got != StateSearchComplete {
		t.Fatalf("state = %v, want SEARCH_COMPLETE", got)
	}
	if got := m.ConfirmedPLPMTU(); got != newMTU {
		t.Fatalf("recovered PLPMTU = %d, want %d", got, newMTU)
	}
	if got := m.CurrentMPS(); got != newMTU-20 {
		t.Fatalf("recovered MPS = %d, want %d", got, newMTU-20)
	}
}

func TestForgedPTBRejectedAndValidPTBAccepted(t *testing.T) {
	m, sender, clock := newTestMachine(t, SearchBinary)
	if err := m.Enable(); err != nil {
		t.Fatal(err)
	}
	m.ProbeAcked(100)
	for i := 0; i < 50 && m.State() == StateSearch; i++ {
		m.ProbeAcked(sender.last())
	}
	if m.State() != StateSearchComplete || m.ConfirmedPLPMTU() != 1000 {
		t.Fatalf("setup failed: state=%v confirmed=%d", m.State(), m.ConfirmedPLPMTU())
	}

	// Forged oversized PTB: reports an MTU >= current PLPMTU. Must be ignored.
	if err := m.HandlePTB(1000); !errors.Is(err, ErrInvalidPTB) {
		t.Fatalf("PTB 1000 err = %v, want ErrInvalidPTB", err)
	}
	if err := m.HandlePTB(9000); !errors.Is(err, ErrInvalidPTB) {
		t.Fatalf("PTB 9000 err = %v, want ErrInvalidPTB", err)
	}
	// PTB below MIN_PLPMTU is also rejected to protect the floor.
	if err := m.HandlePTB(99); !errors.Is(err, ErrInvalidPTB) {
		t.Fatalf("PTB 99 err = %v, want ErrInvalidPTB", err)
	}
	if got := m.State(); got != StateSearchComplete {
		t.Fatalf("state after forged PTB = %v, want SEARCH_COMPLETE", got)
	}
	if got := m.MaxPLPMTU(); got != 1000 {
		t.Fatalf("MAX_PLPMTU = %d, want unchanged 1000", got)
	}

	// A legitimate shrink signal is accepted and immediately falls back.
	if err := m.HandlePTB(600); err != nil {
		t.Fatalf("valid PTB rejected: %v", err)
	}
	if got := m.MaxPLPMTU(); got != 600 {
		t.Fatalf("MAX_PLPMTU = %d, want 600", got)
	}
	if got := m.CurrentPLPMTU(); got != 100 {
		t.Fatalf("PLPMTU after valid PTB = %d, want base 100", got)
	}
	if got := m.State(); got != StateSearch {
		t.Fatalf("state = %v, want SEARCH", got)
	}

	// Converge under the new ceiling.
	const newMTU = 550
	for i := 0; i < 100 && m.State() == StateSearch; i++ {
		size := sender.last()
		if size <= newMTU {
			m.ProbeAcked(size)
		} else {
			failProbes(m, clock, sender)
		}
	}
	if got := m.ConfirmedPLPMTU(); got != newMTU {
		t.Fatalf("confirmed = %d, want %d", got, newMTU)
	}

	snap := m.Snapshot()
	if snap.PTBRejected != 3 || snap.PTBAccepted != 1 {
		t.Fatalf("PTB counters = %+v, want 3 rejected / 1 accepted", snap)
	}
}

func TestPTBRangeCheckDuringSearchUsesProbedSize(t *testing.T) {
	m, sender, _ := newTestMachine(t, SearchBinary)
	if err := m.Enable(); err != nil {
		t.Fatal(err)
	}
	m.ProbeAcked(100) // -> SEARCH
	probed := sender.last()

	// PTB at or above the in-flight PROBED_SIZE is a forgery for this search.
	if err := m.HandlePTB(probed); !errors.Is(err, ErrInvalidPTB) {
		t.Fatalf("PTB at PROBED_SIZE err = %v, want ErrInvalidPTB", err)
	}
	// A smaller value is accepted even though it exceeds the confirmed size.
	if err := m.HandlePTB(probed - 1); err != nil {
		t.Fatalf("PTB below PROBED_SIZE rejected: %v", err)
	}
	if got := m.MaxPLPMTU(); got != probed-1 {
		t.Fatalf("MAX_PLPMTU = %d, want %d", got, probed-1)
	}
}

func TestErrorStateRetriesAndRecovers(t *testing.T) {
	m, sender, clock := newTestMachine(t, SearchBinary)
	if err := m.Enable(); err != nil {
		t.Fatal(err)
	}

	// Base probe black-holed at the minimum size: MAX_PROBES -> ERROR.
	failProbes(m, clock, sender)
	if got := m.State(); got != StateError {
		t.Fatalf("state = %v, want ERROR", got)
	}
	if m.ErrorDeadline().IsZero() {
		t.Fatal("ERROR retry timer not armed")
	}
	// MPS remains usable at the guaranteed floor, no deadlock.
	if got := m.CurrentMPS(); got < 80 {
		t.Fatalf("MPS in ERROR = %d, want >= 80", got)
	}

	// Before the retry deadline nothing happens.
	clock.advance(m.cfg.ErrorRetryTimer - time.Second)
	m.Poll()
	if got := m.State(); got != StateError {
		t.Fatalf("state = %v, still want ERROR before retry", got)
	}

	// Timer expiry re-validates the base; a successful probe restarts search.
	clock.advance(time.Second)
	m.Poll()
	if got := m.State(); got != StateBase {
		t.Fatalf("state = %v, want BASE after ERROR retry", got)
	}
	m.ProbeAcked(sender.last())
	if got := m.State(); got != StateSearch {
		t.Fatalf("state = %v, want SEARCH", got)
	}
}

func TestRaiseTimerReProbesUpwardAfterShrink(t *testing.T) {
	m, sender, clock := newTestMachine(t, SearchBinary)
	if err := m.Enable(); err != nil {
		t.Fatal(err)
	}
	m.ProbeAcked(100)
	// Settle at 400.
	const lowMTU = 400
	for i := 0; i < 100 && m.State() == StateSearch; i++ {
		size := sender.last()
		if size <= lowMTU {
			m.ProbeAcked(size)
		} else {
			failProbes(m, clock, sender)
		}
	}
	if got := m.ConfirmedPLPMTU(); got != lowMTU {
		t.Fatalf("confirmed = %d, want %d", got, lowMTU)
	}

	// Path recovers; PMTU_RAISE_TIMER expiry must restart upward probing.
	clock.advance(m.cfg.RaiseTimer)
	m.Poll()
	if got := m.State(); got != StateSearch {
		t.Fatalf("state after raise timer = %v, want SEARCH", got)
	}
	for i := 0; i < 100 && m.State() == StateSearch; i++ {
		m.ProbeAcked(sender.last())
	}
	if got := m.ConfirmedPLPMTU(); got != 1000 {
		t.Fatalf("re-raised PLPMTU = %d, want 1000", got)
	}
}

func TestStepModeAdditiveExploration(t *testing.T) {
	m, sender, _ := newTestMachine(t, SearchStep)
	if err := m.Enable(); err != nil {
		t.Fatal(err)
	}
	m.ProbeAcked(100)

	// Additive growth: 200, 300, ... up to the 1000 ceiling.
	want := 200
	for m.State() == StateSearch {
		if got := sender.last(); got != want {
			t.Fatalf("probe = %d, want additive candidate %d", got, want)
		}
		m.ProbeAcked(sender.last())
		if want < 1000 {
			want += 100
		}
	}
	if got := m.ConfirmedPLPMTU(); got != 1000 {
		t.Fatalf("step-mode confirmed = %d, want 1000", got)
	}
}

func TestMPSNeverBelowGuarantee(t *testing.T) {
	m, sender, clock := newTestMachine(t, SearchBinary)
	if err := m.Enable(); err != nil {
		t.Fatal(err)
	}
	m.ProbeAcked(100)
	for i := 0; i < 50 && m.State() == StateSearch; i++ {
		m.ProbeAcked(sender.last())
	}

	// Drive several shrink/raise cycles and assert the MPS floor always holds.
	for cycle := 0; cycle < 5; cycle++ {
		m.DataLost()
		for i := 0; i < 100 && m.State() == StateSearch; i++ {
			size := sender.last()
			if size <= 100+cycle*50 {
				m.ProbeAcked(size)
			} else {
				failProbes(m, clock, sender)
			}
		}
		if got := m.CurrentMPS(); got < 80 {
			t.Fatalf("cycle %d MPS = %d below 80", cycle, got)
		}
		clock.advance(m.cfg.RaiseTimer)
		m.Poll()
	}
}

func TestPTBLowersBaseAboveMinAndHoldsFloor(t *testing.T) {
	cfg := testConfig(SearchBinary)
	cfg.BasePMTU = 300 // BASE above MIN_PLPMTU
	clock := &fakeClock{t: time.Unix(1_000_000, 0)}
	sender := &fakeSender{}
	m, err := NewMachine(sender, cfg, WithClock(clock))
	if err != nil {
		t.Fatalf("NewMachine: %v", err)
	}
	if err := m.Enable(); err != nil {
		t.Fatal(err)
	}

	// Valid PTB in BASE: 100 <= 150 < 300, lowers BASE_PLPMTU in-band.
	if err := m.HandlePTB(150); err != nil {
		t.Fatalf("base PTB rejected: %v", err)
	}
	if got := m.BasePLPMTU(); got != 150 {
		t.Fatalf("BASE_PLPMTU = %d, want 150", got)
	}
	if got := sender.last(); got != 150 {
		t.Fatalf("new base probe = %d, want 150", got)
	}

	// PTB below MIN_PLPMTU must never push the base through the floor.
	if err := m.HandlePTB(99); !errors.Is(err, ErrInvalidPTB) {
		t.Fatalf("sub-min PTB err = %v, want ErrInvalidPTB", err)
	}
	if got := m.BasePLPMTU(); got != 150 {
		t.Fatalf("BASE_PLPMTU = %d, want unchanged 150", got)
	}
	if got := m.CurrentMPS(); got < 80 {
		t.Fatalf("MPS = %d below floor 80", got)
	}
}

func TestInvalidConfigurationsRejected(t *testing.T) {
	sender := &fakeSender{}
	cases := map[string]Config{
		"negative sizes":      {MinPMTU: -1, BasePMTU: -1, MaxPMTU: -1, HeaderOverhead: 20},
		"min above base":      {MinPMTU: 200, BasePMTU: 100, MaxPMTU: 1000, HeaderOverhead: 20},
		"base above max":      {MinPMTU: 100, BasePMTU: 1200, MaxPMTU: 1000, HeaderOverhead: 20},
		"overhead too large":  {MinPMTU: 100, BasePMTU: 100, MaxPMTU: 1000, HeaderOverhead: 100},
		"bad mps":             {MinPMTU: 100, BasePMTU: 100, MaxPMTU: 1000, HeaderOverhead: 20, MinMPS: 999},
		"negative max probes": {MinPMTU: 100, BasePMTU: 100, MaxPMTU: 1000, HeaderOverhead: 20, MaxProbes: -1},
	}
	for name, cfg := range cases {
		if _, err := NewMachine(sender, cfg); !errors.Is(err, ErrInvalidConfig) {
			t.Fatalf("%s: err = %v, want ErrInvalidConfig", name, err)
		}
	}
	if _, err := NewMachine(nil, testConfig(SearchBinary)); !errors.Is(err, ErrInvalidConfig) {
		t.Fatalf("nil sender: err = %v, want ErrInvalidConfig", err)
	}
}

func TestDisableClearsTimersAndKeepsMPSFloor(t *testing.T) {
	m, sender, _ := newTestMachine(t, SearchBinary)
	if err := m.Enable(); err != nil {
		t.Fatal(err)
	}
	m.ProbeAcked(100)
	m.Disable()
	if got := m.State(); got != StateDisabled {
		t.Fatalf("state = %v, want DISABLED", got)
	}
	if !m.ProbeDeadline().IsZero() || !m.RaiseDeadline().IsZero() {
		t.Fatal("timers not cleared after Disable")
	}
	if got := m.CurrentMPS(); got != 80 {
		t.Fatalf("MPS after disable = %d, want floor 80", got)
	}
	// Re-enable starts a fresh discovery.
	if err := m.Enable(); err != nil {
		t.Fatalf("re-enable: %v", err)
	}
	if got := sender.last(); got != 100 {
		t.Fatalf("probe after re-enable = %d, want 100", got)
	}
}

func TestConcurrentAccessIsSafe(t *testing.T) {
	m, sender, _ := newTestMachine(t, SearchBinary)
	if err := m.Enable(); err != nil {
		t.Fatal(err)
	}
	var wg sync.WaitGroup
	for i := 0; i < 8; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for j := 0; j < 200; j++ {
				m.State()
				m.CurrentPLPMTU()
				m.CurrentMPS()
				m.Snapshot()
				m.HandlePTB(50) // always rejected, exercises counters
				if size := sender.last(); size > 0 {
					m.ProbeAcked(size)
				}
				m.Poll()
			}
		}()
	}
	wg.Wait()
}
