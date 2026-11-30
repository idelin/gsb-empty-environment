package quic

import "time"

// CongestionController is the interface the recovery engine uses to account
// for acknowledged bytes, loss/ECN congestion events and persistent
// congestion.
type CongestionController interface {
	// OnPacketsAcked accounts for bytesAcked bytes newly acknowledged.
	OnPacketsAcked(now time.Time, bytesAcked int)
	// OnCongestionEvent signals a congestion event (packet loss or an
	// increase in the ECN-CE counter). It is called at most once per event.
	OnCongestionEvent(now time.Time)
	// OnPersistentCongestion signals that persistent congestion was declared.
	OnPersistentCongestion(now time.Time)
	// CongestionWindow returns the current congestion window in bytes.
	CongestionWindow() int
	// SlowStartThreshold returns the current slow start threshold in bytes.
	SlowStartThreshold() int
}

// NewReno is a minimal RFC 9002 congestion controller. It uses the initial and
// minimum window sizes from Section 7.2, congestion avoidance growth from
// Section 7.3.1 and the 0.5 loss reduction factor from Section 7.3.2.
type NewReno struct {
	maxDatagramSize int
	cwnd            int
	ssthresh        int
}

// NewNewReno returns a NewReno controller configured for maxDatagramSize.
func NewNewReno(maxDatagramSize int) *NewReno {
	if maxDatagramSize <= 0 {
		maxDatagramSize = DefaultMaxDatagramSize
	}
	cwnd := InitialCongestionWindow(maxDatagramSize)
	return &NewReno{
		maxDatagramSize: maxDatagramSize,
		cwnd:            cwnd,
		ssthresh:        maxCwnd,
	}
}

// InitialCongestionWindow returns the RFC 9002 Section 7.2 initial window:
// min(10 * max_datagram_size, max(2 * max_datagram_size, 14720)).
func InitialCongestionWindow(maxDatagramSize int) int {
	return min(10*maxDatagramSize, max(2*maxDatagramSize, 14720))
}

// MinimumCongestionWindow returns kMinimumWindow = 2 * max_datagram_size.
func MinimumCongestionWindow(maxDatagramSize int) int {
	return 2 * maxDatagramSize
}

// OnPacketsAcked increases the congestion window by
// max_datagram_size * bytes_acked / congestion_window.
func (c *NewReno) OnPacketsAcked(_ time.Time, bytesAcked int) {
	if bytesAcked <= 0 || c.cwnd <= 0 {
		return
	}
	increase := c.maxDatagramSize * bytesAcked / c.cwnd
	if increase < 1 {
		increase = 1
	}
	if c.cwnd > maxCwnd-increase {
		c.cwnd = maxCwnd
		return
	}
	c.cwnd += increase
}

// OnCongestionEvent halves the congestion window, bounded below by
// kMinimumWindow.
func (c *NewReno) OnCongestionEvent(_ time.Time) {
	c.cwnd = max(c.cwnd/2, MinimumCongestionWindow(c.maxDatagramSize))
	c.ssthresh = c.cwnd
}

// OnPersistentCongestion resets the congestion window to kMinimumWindow.
func (c *NewReno) OnPersistentCongestion(_ time.Time) {
	c.cwnd = MinimumCongestionWindow(c.maxDatagramSize)
	c.ssthresh = c.cwnd
}

// CongestionWindow implements CongestionController.
func (c *NewReno) CongestionWindow() int { return c.cwnd }

// SlowStartThreshold implements CongestionController.
func (c *NewReno) SlowStartThreshold() int { return c.ssthresh }

// MaxDatagramSize returns the maximum datagram size used for window sizing.
func (c *NewReno) MaxDatagramSize() int { return c.maxDatagramSize }
