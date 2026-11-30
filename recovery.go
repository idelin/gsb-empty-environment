package quic

import "time"

// Config configures a Recovery instance. The zero value is usable: all fields
// fall back to their RFC defaults.
type Config struct {
	// MaxDatagramSize is used for congestion window sizing. Defaults to
	// DefaultMaxDatagramSize.
	MaxDatagramSize int
	// MaxAckDelay is the peer's max_ack_delay transport parameter. It is
	// subtracted (clamped) from RTT samples in the Application Data space and
	// added to Application Data PTO periods. Defaults to DefaultMaxAckDelay.
	MaxAckDelay time.Duration
	// InitialRTT is kInitialRtt. Defaults to DefaultInitialRTT.
	InitialRTT time.Duration
	// IsServer selects the server role for anti-amplification handling.
	IsServer bool
	// ECNEnabled starts ECN validation in the testing state.
	ECNEnabled bool
	// ProbesPerPTO is the number of probes requested on PTO expiry (1 or 2).
	// Defaults to DefaultProbesPerPTO; values above 2 are clamped to 2.
	ProbesPerPTO int
	// CongestionController overrides the default NewReno controller.
	CongestionController CongestionController
}

// PacketLost describes one packet declared lost.
type PacketLost struct {
	Space        SpaceID
	PacketNumber PacketNumber
	Size         int
	AckEliciting bool
	TimeSent     time.Time
}

// AckOutcome reports the effects of processing one ACK frame.
type AckOutcome struct {
	Space SpaceID
	// Ignored is set when the ACK frame belongs to a discarded space and was
	// therefore ignored.
	Ignored bool

	NewlyAcked []PacketNumber

	RTTUpdated   bool
	HasRTTSample bool
	LatestRTT    time.Duration
	SmoothedRTT  time.Duration
	RTTVar       time.Duration
	MinRTT       time.Duration

	Lost                 []PacketLost
	PersistentCongestion bool
	// CongestionEvent is set when the congestion controller was notified of a
	// loss event or a valid ECN-CE increase (at most once per ACK).
	CongestionEvent bool

	ECNFailed   bool
	ECNFailure  ECNFailureReason
	CEIncrement uint64
}

// TimerKind identifies which RFC 9002 timer is armed.
type TimerKind uint8

const (
	// TimerLoss is the time-threshold loss detection timer.
	TimerLoss TimerKind = iota + 1
	// TimerPTO is the probe timeout timer.
	TimerPTO
)

// String implements fmt.Stringer.
func (k TimerKind) String() string {
	switch k {
	case TimerLoss:
		return "loss"
	case TimerPTO:
		return "pto"
	default:
		return "none"
	}
}

// Timer is the loss detection timer the caller should arm. Only one timer is
// active at a time; the loss timer takes precedence over the PTO timer.
type Timer struct {
	Kind     TimerKind
	Space    SpaceID
	Deadline time.Time
}

// TimeoutKind identifies what expired.
type TimeoutKind uint8

const (
	// TimeoutNone is the zero value.
	TimeoutNone TimeoutKind = iota
	// TimeoutLoss means the loss detection timer expired.
	TimeoutLoss
	// TimeoutPTO means the PTO timer expired.
	TimeoutPTO
)

// String implements fmt.Stringer.
func (k TimeoutKind) String() string {
	switch k {
	case TimeoutLoss:
		return "loss"
	case TimeoutPTO:
		return "pto"
	default:
		return "none"
	}
}

// TimeoutOutcome reports what happened when the loss detection timer fired.
type TimeoutOutcome struct {
	Kind  TimeoutKind
	Space SpaceID

	// For TimeoutPTO: how many ack-eliciting probe packets the caller should
	// send, the new backoff count and the new PTO period.
	ProbePackets int
	PTOCount     int
	PTOPeriod    time.Duration

	// For TimeoutLoss:
	Lost                 []PacketLost
	PersistentCongestion bool
	CongestionEvent      bool
}

// Recovery is the RFC 9002 loss recovery engine. It is not safe for
// concurrent use.
type Recovery struct {
	cfg          Config
	maxAckDelay  time.Duration
	probesPerPTO int

	spaces [numSpaces]packetNumberSpace
	rtt    rttEstimator
	cc     CongestionController
	ecn    ecnValidator

	ptoCount      int
	bytesInFlight int

	// Server anti-amplification accounting.
	bytesReceived        int64
	bytesSent            int64
	peerAddressValidated bool

	handshakeConfirmed bool

	// Send-time history used for persistent congestion detection.
	ackedTimes []time.Time
	lostTimes  []time.Time
}

// New creates a Recovery instance.
func New(cfg Config) (*Recovery, error) {
	if cfg.MaxDatagramSize < 0 || cfg.MaxAckDelay < 0 || cfg.InitialRTT < 0 || cfg.ProbesPerPTO < 0 {
		return nil, ErrInvalidConfig
	}
	if cfg.MaxDatagramSize == 0 {
		cfg.MaxDatagramSize = DefaultMaxDatagramSize
	}
	if cfg.MaxAckDelay == 0 {
		cfg.MaxAckDelay = DefaultMaxAckDelay
	}
	if cfg.InitialRTT == 0 {
		cfg.InitialRTT = DefaultInitialRTT
	}
	if cfg.ProbesPerPTO == 0 {
		cfg.ProbesPerPTO = DefaultProbesPerPTO
	}
	if cfg.ProbesPerPTO > 2 {
		cfg.ProbesPerPTO = 2
	}

	cc := cfg.CongestionController
	if cc == nil {
		cc = NewNewReno(cfg.MaxDatagramSize)
	}

	r := &Recovery{
		cfg:          cfg,
		maxAckDelay:  cfg.MaxAckDelay,
		probesPerPTO: cfg.ProbesPerPTO,
		rtt:          newRTTEstimator(cfg.InitialRTT),
		cc:           cc,
		ecn:          newECNValidator(cfg.ECNEnabled),
	}
	for i := range r.spaces {
		r.spaces[i].id = SpaceID(i)
	}
	return r, nil
}

func (r *Recovery) spaceAt(id SpaceID) *packetNumberSpace {
	if !id.valid() {
		return nil
	}
	return &r.spaces[id]
}

// OnPacketSent records a newly sent packet. now is used when p.TimeSent is
// zero. Packet numbers must strictly increase within a space.
func (r *Recovery) OnPacketSent(now time.Time, p SentPacket) error {
	sp := r.spaceAt(p.Space)
	if sp == nil {
		return ErrUnknownSpace
	}
	if sp.discarded {
		return ErrSpaceDiscarded
	}
	if p.Size <= 0 {
		return ErrInvalidPacketSize
	}
	if !p.ECN.valid() {
		return ErrInvalidECN
	}
	if p.TimeSent.IsZero() {
		p.TimeSent = now
	}
	if p.AckEliciting {
		p.InFlight = true
	}
	if err := sp.insert(&p); err != nil {
		return err
	}
	if p.InFlight {
		sp.bytesInFlight += p.Size
		r.bytesInFlight += p.Size
	}
	if p.AckEliciting {
		sp.ackElicitingInFlight++
		sp.timeOfLastAckEliciting = p.TimeSent
	}
	if r.cfg.IsServer {
		r.bytesSent += int64(p.Size)
	}
	return nil
}

// OnAckReceived processes an ACK frame for one packet number space. It
// performs RTT sampling, ECN validation, congestion accounting and hybrid
// loss detection, in that order.
func (r *Recovery) OnAckReceived(now time.Time, space SpaceID, frame AckFrame) (AckOutcome, error) {
	var out AckOutcome
	out.Space = space

	sp := r.spaceAt(space)
	if sp == nil {
		return out, ErrUnknownSpace
	}
	if sp.discarded {
		out.Ignored = true
		return out, nil
	}
	if err := frame.normalize(); err != nil {
		return out, err
	}

	acked, kept := sp.takeAcked(&frame)
	sp.packets = kept

	var anyAckEliciting bool
	bytesAcked := 0
	for _, p := range acked {
		if p.InFlight {
			sp.bytesInFlight -= p.Size
			r.bytesInFlight -= p.Size
			bytesAcked += p.Size
		}
		if p.AckEliciting {
			sp.ackElicitingInFlight--
			anyAckEliciting = true
		}
		out.NewlyAcked = append(out.NewlyAcked, p.PacketNumber)
		r.ackedTimes = append(r.ackedTimes, p.TimeSent)
	}

	largest := frame.LargestAcked()
	largestIsNew := !sp.hasLargestAcked || largest > sp.largestAcked
	if largestIsNew {
		sp.largestAcked = largest
		sp.hasLargestAcked = true
	}

	var ecnRes ecnValidation
	if r.ecn.enabled() {
		ecnRes = r.ecn.validate(space, acked, frame.ECN)
		if ecnRes.Failed {
			out.ECNFailed = true
			out.ECNFailure = ecnRes.Reason
		}
	}

	stats := r.rtt.snap()
	out.HasRTTSample = stats.HasSample
	out.LatestRTT = stats.LatestRTT
	out.SmoothedRTT = stats.SmoothedRTT
	out.RTTVar = stats.RTTVar
	out.MinRTT = stats.MinRTT

	if len(acked) == 0 {
		return out, nil
	}

	// RTT sampling requires the largest acknowledged packet number to be
	// newly acknowledged and at least one newly acknowledged packet to be
	// ack-eliciting (RFC 9002 Section 5.1). The sample is taken from the
	// send time of the largest acknowledged packet.
	if largestIsNew && anyAckEliciting {
		for _, p := range acked {
			if p.PacketNumber == largest {
				if r.rtt.update(now.Sub(p.TimeSent), frame.AckDelay, space, r.maxAckDelay) {
					out.RTTUpdated = true
				}
				break
			}
		}
	}

	if bytesAcked > 0 {
		r.cc.OnPacketsAcked(now, bytesAcked)
	}
	if anyAckEliciting {
		r.ptoCount = 0
	}
	if ecnRes.ValidCE {
		r.cc.OnCongestionEvent(now)
		out.CongestionEvent = true
		out.CEIncrement = ecnRes.CEIncrement
	}

	info := r.handleLosses(now, r.detectLost(sp, now))
	out.Lost = info.lost
	out.PersistentCongestion = info.persistentCongestion
	out.CongestionEvent = out.CongestionEvent || info.congestionEvent

	r.trimHistory()
	return out, nil
}

// LossDetectionDelay returns the current time threshold:
// max(kTimeThreshold * max(latest_rtt, smoothed_rtt), kGranularity).
func (r *Recovery) LossDetectionDelay() time.Duration {
	reference := max(r.rtt.stats.LatestRTT, r.rtt.stats.SmoothedRTT)
	delay := reference * TimeThresholdNum / TimeThresholdDen
	if delay < Granularity {
		delay = Granularity
	}
	return delay
}

// detectLost applies the hybrid packet/time threshold rules from RFC 9002
// Section 6.1.1 to one packet number space, removes lost packets from the
// sent-packet table and records the next loss timer time.
func (r *Recovery) detectLost(sp *packetNumberSpace, now time.Time) []*SentPacket {
	if !sp.hasLargestAcked {
		sp.lossTime = time.Time{}
		return nil
	}

	lossDelay := r.LossDetectionDelay()
	lostSendTime := now.Add(-lossDelay)

	var lost, kept []*SentPacket
	var lossTime time.Time
	for _, p := range sp.packets {
		if p.PacketNumber > sp.largestAcked {
			kept = append(kept, p)
			continue
		}
		if sp.largestAcked >= PacketThreshold && p.PacketNumber+PacketThreshold <= sp.largestAcked {
			lost = append(lost, p)
			continue
		}
		if !p.TimeSent.After(lostSendTime) {
			lost = append(lost, p)
			continue
		}
		deadline := p.TimeSent.Add(lossDelay)
		if lossTime.IsZero() || deadline.Before(lossTime) {
			lossTime = deadline
		}
		kept = append(kept, p)
	}

	sp.packets = kept
	sp.lossTime = lossTime
	for _, p := range lost {
		if p.InFlight {
			sp.bytesInFlight -= p.Size
			r.bytesInFlight -= p.Size
		}
		if p.AckEliciting {
			sp.ackElicitingInFlight--
		}
	}
	return lost
}

type lossInfo struct {
	lost                 []PacketLost
	persistentCongestion bool
	congestionEvent      bool
}

func (r *Recovery) handleLosses(now time.Time, lost []*SentPacket) lossInfo {
	var info lossInfo
	if len(lost) == 0 {
		return info
	}

	lostBytes := 0
	for _, p := range lost {
		info.lost = append(info.lost, PacketLost{
			Space:        p.Space,
			PacketNumber: p.PacketNumber,
			Size:         p.Size,
			AckEliciting: p.AckEliciting,
			TimeSent:     p.TimeSent,
		})
		if p.InFlight {
			lostBytes += p.Size
		}
	}

	if lostBytes > 0 {
		r.cc.OnCongestionEvent(now)
		info.congestionEvent = true
	}
	if r.detectPersistentCongestion(lost) {
		r.cc.OnPersistentCongestion(now)
		r.ptoCount = 0
		info.persistentCongestion = true
	}
	r.trimHistory()
	return info
}

// persistentCongestionPeriod returns
// kPersistentCongestionThreshold * (smoothed_rtt +
// max(4*rttvar, kGranularity) + max_ack_delay).
func (r *Recovery) persistentCongestionPeriod() time.Duration {
	stats := r.rtt.stats
	return PersistentCongestionThreshold * (stats.SmoothedRTT + max(4*stats.RTTVar, Granularity) + r.maxAckDelay)
}

// detectPersistentCongestion implements RFC 9002 Section 7.6. A period of
// persistent congestion exists when the span between the earliest and latest
// lost ack-eliciting packets exceeds the persistent congestion duration and no
// packet sent inside that span was acknowledged.
func (r *Recovery) detectPersistentCongestion(lost []*SentPacket) bool {
	if !r.rtt.stats.HasSample {
		return false
	}

	added := false
	for _, p := range lost {
		if p.AckEliciting {
			r.lostTimes = append(r.lostTimes, p.TimeSent)
			added = true
		}
	}
	if !added {
		// The most recent loss must itself be ack-eliciting.
		return false
	}

	earliest, latest := r.lostTimes[0], r.lostTimes[0]
	for _, t := range r.lostTimes[1:] {
		if t.Before(earliest) {
			earliest = t
		}
		if t.After(latest) {
			latest = t
		}
	}
	if latest.Sub(earliest) <= r.persistentCongestionPeriod() {
		return false
	}
	for _, t := range r.ackedTimes {
		if !t.Before(earliest) && !t.After(latest) {
			return false
		}
	}

	r.lostTimes = nil
	r.ackedTimes = nil
	return true
}

func (r *Recovery) trimHistory() {
	if len(r.ackedTimes) > maxHistorySamples {
		r.ackedTimes = r.ackedTimes[len(r.ackedTimes)-maxHistorySamples:]
	}
	if len(r.lostTimes) > maxHistorySamples {
		r.lostTimes = r.lostTimes[len(r.lostTimes)-maxHistorySamples:]
	}
}

// ptoDuration returns the current PTO period, including exponential backoff
// for pto_count.
func (r *Recovery) ptoDuration() time.Duration {
	d := r.rtt.ptoBase()
	if r.ptoCount > 62 {
		return maxPTOPeriod
	}
	shift := uint(r.ptoCount)
	if d > maxPTOPeriod>>shift {
		return maxPTOPeriod
	}
	return d << shift
}

func (r *Recovery) hasAckElicitingInFlight() bool {
	for i := range r.spaces {
		if r.spaces[i].ackElicitingInFlight > 0 {
			return true
		}
	}
	return false
}

// ptoTime implements GetPtoTimeAndSpace from RFC 9002 Appendix A.9.
func (r *Recovery) ptoTime() (Timer, bool) {
	if !r.hasAckElicitingInFlight() {
		return Timer{}, false
	}
	// A server that cannot send because of the 3x anti-amplification limit
	// must not arm a PTO: it cannot send a probe and relies on the client
	// (RFC 9002 Section 6.2.1).
	if r.cfg.IsServer && !r.peerAddressValidated && r.AmplificationBlocked() {
		return Timer{}, false
	}

	duration := r.ptoDuration()
	var best Timer
	found := false
	for i := range r.spaces {
		sp := &r.spaces[i]
		if sp.discarded || sp.ackElicitingInFlight == 0 {
			continue
		}
		if sp.id == SpaceApplication && !r.handshakeConfirmed {
			// RFC 9002 Section 6.2.1: no Application Data PTO before the
			// handshake is confirmed.
			continue
		}
		deadline := sp.timeOfLastAckEliciting.Add(duration)
		if sp.id == SpaceApplication {
			deadline = deadline.Add(r.maxAckDelay)
		}
		if !found || deadline.Before(best.Deadline) {
			best = Timer{Kind: TimerPTO, Space: sp.id, Deadline: deadline}
			found = true
		}
	}
	return best, found
}

// NextTimer returns the single timer the caller should arm. The loss timer
// always takes precedence over the PTO timer. The second return value is false
// when no timer should be armed.
func (r *Recovery) NextTimer() (Timer, bool) {
	var best Timer
	found := false
	for i := range r.spaces {
		sp := &r.spaces[i]
		if sp.discarded || sp.lossTime.IsZero() {
			continue
		}
		if !found || sp.lossTime.Before(best.Deadline) {
			best = Timer{Kind: TimerLoss, Space: sp.id, Deadline: sp.lossTime}
			found = true
		}
	}
	if found {
		return best, true
	}
	return r.ptoTime()
}

// OnLossDetectionTimeout handles expiry of the timer returned by NextTimer.
// For the loss timer it declares losses; for the PTO timer it increments
// pto_count and tells the caller which space to probe.
func (r *Recovery) OnLossDetectionTimeout(now time.Time) (TimeoutOutcome, error) {
	var out TimeoutOutcome
	timer, ok := r.NextTimer()
	if !ok {
		return out, ErrNoTimer
	}
	if timer.Deadline.After(now) {
		return out, ErrTimerNotExpired
	}

	if timer.Kind == TimerLoss {
		sp := &r.spaces[timer.Space]
		info := r.handleLosses(now, r.detectLost(sp, now))
		out.Kind = TimeoutLoss
		out.Space = timer.Space
		out.Lost = info.lost
		out.PersistentCongestion = info.persistentCongestion
		out.CongestionEvent = info.congestionEvent
		return out, nil
	}

	r.ptoCount++
	out.Kind = TimeoutPTO
	out.Space = timer.Space
	out.ProbePackets = r.probesPerPTO
	out.PTOCount = r.ptoCount
	out.PTOPeriod = r.ptoDuration()
	return out, nil
}

// OnBytesReceived accounts bytes received from the peer, which raises the
// server's 3x anti-amplification budget.
func (r *Recovery) OnBytesReceived(n int) {
	if n > 0 {
		r.bytesReceived += int64(n)
	}
}

// AmplificationBlocked reports whether the server currently cannot send
// because it has reached three times the bytes received on the path.
func (r *Recovery) AmplificationBlocked() bool {
	if !r.cfg.IsServer || r.peerAddressValidated {
		return false
	}
	return r.bytesSent >= 3*r.bytesReceived
}

// SetPeerAddressValidated marks the client's address as validated, lifting the
// anti-amplification limit.
func (r *Recovery) SetPeerAddressValidated() { r.peerAddressValidated = true }

// PeerAddressValidated reports whether the anti-amplification limit has been
// lifted.
func (r *Recovery) PeerAddressValidated() bool { return r.peerAddressValidated }

// SetHandshakeConfirmed marks the handshake as confirmed, enabling the
// Application Data PTO timer.
func (r *Recovery) SetHandshakeConfirmed() { r.handshakeConfirmed = true }

// HandshakeConfirmed reports whether the handshake has been confirmed.
func (r *Recovery) HandshakeConfirmed() bool { return r.handshakeConfirmed }

// DiscardSpace discards a packet number space, releasing its bytes in flight.
// Timers are recomputed implicitly by NextTimer. Discarding an already
// discarded space is a no-op.
func (r *Recovery) DiscardSpace(space SpaceID) error {
	sp := r.spaceAt(space)
	if sp == nil {
		return ErrUnknownSpace
	}
	if sp.discarded {
		return nil
	}
	r.bytesInFlight -= sp.bytesInFlight
	sp.packets = nil
	sp.bytesInFlight = 0
	sp.ackElicitingInFlight = 0
	sp.lossTime = time.Time{}
	sp.timeOfLastAckEliciting = time.Time{}
	sp.discarded = true
	sp.hasLastECN = false
	return nil
}

// SpaceDiscarded reports whether space has been discarded.
func (r *Recovery) SpaceDiscarded(space SpaceID) bool {
	sp := r.spaceAt(space)
	return sp == nil || sp.discarded
}

// RTTStats returns a snapshot of the RTT estimator.
func (r *Recovery) RTTStats() RTTStats { return r.rtt.snap() }

// PTOPeriod returns the current PTO period including backoff.
func (r *Recovery) PTOPeriod() time.Duration { return r.ptoDuration() }

// PTOCount returns the current PTO backoff exponent.
func (r *Recovery) PTOCount() int { return r.ptoCount }

// CongestionWindow returns the congestion controller's current window.
func (r *Recovery) CongestionWindow() int { return r.cc.CongestionWindow() }

// SlowStartThreshold returns the congestion controller's threshold.
func (r *Recovery) SlowStartThreshold() int { return r.cc.SlowStartThreshold() }

// BytesInFlight returns the total bytes in flight across all spaces.
func (r *Recovery) BytesInFlight() int { return r.bytesInFlight }

// BytesInFlightInSpace returns bytes in flight for one space.
func (r *Recovery) BytesInFlightInSpace(space SpaceID) int {
	sp := r.spaceAt(space)
	if sp == nil {
		return 0
	}
	return sp.bytesInFlight
}

// AckElicitingInFlight returns the number of ack-eliciting packets in flight
// for one space.
func (r *Recovery) AckElicitingInFlight(space SpaceID) int {
	sp := r.spaceAt(space)
	if sp == nil {
		return 0
	}
	return sp.ackElicitingInFlight
}

// PacketsInFlight returns the number of unacknowledged packets in one space.
func (r *Recovery) PacketsInFlight(space SpaceID) int {
	sp := r.spaceAt(space)
	if sp == nil {
		return 0
	}
	return len(sp.packets)
}

// LargestAcked returns largest_acked for one space.
func (r *Recovery) LargestAcked(space SpaceID) (PacketNumber, bool) {
	sp := r.spaceAt(space)
	if sp == nil {
		return 0, false
	}
	return sp.largestAcked, sp.hasLargestAcked
}

// TimeOfLastAckElicitingPacket returns the send time of the most recent
// ack-eliciting packet in one space.
func (r *Recovery) TimeOfLastAckElicitingPacket(space SpaceID) (time.Time, bool) {
	sp := r.spaceAt(space)
	if sp == nil || sp.timeOfLastAckEliciting.IsZero() {
		return time.Time{}, false
	}
	return sp.timeOfLastAckEliciting, true
}

// LossTime returns the pending time-threshold loss timer for one space.
func (r *Recovery) LossTime(space SpaceID) (time.Time, bool) {
	sp := r.spaceAt(space)
	if sp == nil || sp.lossTime.IsZero() {
		return time.Time{}, false
	}
	return sp.lossTime, true
}

// ECNState returns the current ECN validation state.
func (r *Recovery) ECNState() ECNState { return r.ecn.state }

// ECNEnabled reports whether ECN-marked packets may still be sent.
func (r *Recovery) ECNEnabled() bool { return r.ecn.enabled() }
