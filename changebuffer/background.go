package changebuffer

import (
	"sync"
	"time"
)

// CleanOnce performs one background low-water scan step. When the buffer holds
// at least HighWater operations it repeatedly fuses the most pressure-worthy
// page group (lowest IBUF_BITMAP tier first, then largest pending cost) until
// the buffer drops to LowWater or is empty. It is safe to call concurrently
// with submissions; all work is serialized by the engine mutex.
func (e *Engine) CleanOnce() (CleanReport, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.closed {
		return CleanReport{}, ErrClosed
	}
	e.stats.CleanRuns++
	remaining := e.buf.Len()
	if remaining < e.cfg.HighWater {
		return CleanReport{Triggered: false, RemainingOps: remaining}, nil
	}
	report := CleanReport{Triggered: true, RemainingOps: remaining}
	for e.buf.Len() > e.cfg.LowWater {
		pk := e.pickCleanPageLocked()
		if pk == nil {
			break
		}
		merged, err := e.mergePageLocked(*pk)
		if err != nil {
			return report, err
		}
		report.PagesMerged += merged.Pages
		report.OpsMerged += merged.Ops
		if e.buf.Len() == 0 {
			break
		}
	}
	report.RemainingOps = e.buf.Len()
	return report, nil
}

// pickCleanPageLocked selects the next page to fuse: lowest bitmap water tier
// (space pressure) first, then largest pending insert cost, then smallest
// PageID for deterministic ordering. Caller holds e.mu.
func (e *Engine) pickCleanPageLocked() *PageKey {
	pages := e.buf.Pages()
	if len(pages) == 0 {
		return nil
	}
	best := pages[0]
	bestLevel := e.bitmap.Level(best)
	bestCost := e.buf.PendingCost(best)
	for _, pk := range pages[1:] {
		level := e.bitmap.Level(pk)
		cost := e.buf.PendingCost(pk)
		if level < bestLevel ||
			(level == bestLevel && cost > bestCost) ||
			(level == bestLevel && cost == bestCost && pk.Page < best.Page) {
			best = pk
			bestLevel = level
			bestCost = cost
		}
	}
	return &best
}

// Background is a periodic cleaner goroutine.
type Background struct {
	e        *Engine
	interval time.Duration
	stop     chan struct{}
	done     chan struct{}
	once     sync.Once
}

// StartBackground launches the low-water scan loop with the given interval.
// A non-positive interval defaults to 10ms. The cleaner is stopped by
// [Background.Stop] or [Engine.Close].
func (e *Engine) StartBackground(interval time.Duration) *Background {
	if interval <= 0 {
		interval = 10 * time.Millisecond
	}
	bg := &Background{
		e:        e,
		interval: interval,
		stop:     make(chan struct{}),
		done:     make(chan struct{}),
	}
	e.mu.Lock()
	e.bg = bg
	e.mu.Unlock()
	go bg.loop()
	return bg
}

func (b *Background) loop() {
	defer close(b.done)
	ticker := time.NewTicker(b.interval)
	defer ticker.Stop()
	for {
		select {
		case <-b.stop:
			return
		case <-ticker.C:
			_, _ = b.e.CleanOnce()
		}
	}
}

// Stop signals the loop to exit and waits for it.
func (b *Background) Stop() {
	b.once.Do(func() { close(b.stop) })
	<-b.done
}
