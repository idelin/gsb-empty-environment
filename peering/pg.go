package peering

// State is the peering state machine state of a PG.
type State int

const (
	StateReset State = iota
	StatePeering
	StateDown
	StateInactive
	StateActive
)

func (s State) String() string {
	switch s {
	case StateReset:
		return "Reset"
	case StatePeering:
		return "Peering"
	case StateDown:
		return "Down"
	case StateInactive:
		return "Inactive"
	case StateActive:
		return "Active"
	}
	return "Unknown"
}

// PG models the primary-side peering state machine of one placement group.
// It is not safe for concurrent use.
type PG struct {
	Self    int
	Size    int
	MinSize int
	Epoch   uint32

	// Info is the primary's own pg_info, updated to the authoritative
	// positions once peering completes.
	Info Info

	state    State
	maps     []OSDMap
	interval []PastInterval

	contacted     map[int]bool
	confirmedDown map[int]bool
	peerInfo      map[int]Info
	peerLog       map[int]PGLog
	peerMissing   map[int]Missing
	divergent     map[int][]LogEntry

	authShard  int
	acting     []int
	upToDate   map[int]bool
	degraded   bool
	undersized bool

	lastEpochStarted uint32
}

// NewPG creates a PG whose primary is self, with the given pool size and
// min_size, current OSDMap and the primary's own pg_info.
func NewPG(self, size, minSize int, m OSDMap, info Info) *PG {
	pg := &PG{
		Self:             self,
		Size:             size,
		MinSize:          minSize,
		Epoch:            m.Epoch,
		Info:             info,
		state:            StateReset,
		maps:             []OSDMap{m},
		contacted:        map[int]bool{self: true},
		confirmedDown:    map[int]bool{},
		peerInfo:         map[int]Info{self: info},
		peerLog:          map[int]PGLog{},
		peerMissing:      map[int]Missing{},
		divergent:        map[int][]LogEntry{},
		authShard:        -1,
		upToDate:         map[int]bool{},
		lastEpochStarted: info.LastEpochStarted,
	}
	pg.state = StatePeering
	pg.interval = BuildPastIntervals(pg.maps, info.LastEpochClean, minSize)
	return pg
}

// Reset starts a new peering cycle for a newer OSDMap epoch. Epochs must
// advance monotonically; a stale or regressive map is rejected and the
// current state is left untouched (rollback defense).
func (pg *PG) Reset(m OSDMap) bool {
	if m.Epoch <= pg.Epoch {
		return false
	}
	pg.Epoch = m.Epoch
	pg.maps = append(pg.maps, m)
	pg.state = StatePeering
	pg.peerInfo = map[int]Info{pg.Self: pg.Info}
	pg.peerLog = map[int]PGLog{}
	pg.peerMissing = map[int]Missing{}
	pg.divergent = map[int][]LogEntry{}
	pg.contacted = map[int]bool{pg.Self: true}
	pg.upToDate = map[int]bool{}
	pg.authShard = -1
	pg.acting = nil
	pg.degraded = false
	pg.undersized = false
	pg.interval = BuildPastIntervals(pg.maps, pg.Info.LastEpochClean, pg.MinSize)
	return true
}

// GetInfo records the pg_info probed from osd and marks it contacted. A
// PG stuck in Down or Inactive re-enters Peering so the new information
// can unblock it and the acting set is recomputed.
func (pg *PG) GetInfo(osd int, info Info) {
	pg.peerInfo[osd] = info
	pg.contacted[osd] = true
	if pg.state == StateDown || pg.state == StateReset || pg.state == StateInactive {
		pg.state = StatePeering
	}
}

// GetLog records the PG log fetched from osd.
func (pg *PG) GetLog(osd int, log PGLog) {
	pg.peerLog[osd] = log
}

// GetMissing records a missing set reported by osd.
func (pg *PG) GetMissing(osd int, m Missing) {
	pg.peerMissing[osd] = m
}

// MarkOSDDown records osd as confirmed down by the monitors. Confirmed-down
// members are excluded from past-interval coverage requirements.
func (pg *PG) MarkOSDDown(osd int) {
	pg.confirmedDown[osd] = true
}

// PastIntervals returns the intervals built at the last Reset.
func (pg *PG) PastIntervals() []PastInterval {
	return append([]PastInterval(nil), pg.interval...)
}

// BlockedIntervals returns the maybe_went_rw intervals that currently lack
// sufficient pg_info coverage.
func (pg *PG) BlockedIntervals() []PastInterval {
	return CheckPastIntervalsCovered(pg.interval, pg.MinSize, pg.contacted, pg.confirmedDown)
}

// ChooseActing elects the authoritative log and computes, for every
// contacted peer, the divergent entries to roll back and the Missing set
// to replay. It fails (leaving the PG Down) when a maybe_went_rw past
// interval is uncovered or every candidate info is incomplete.
func (pg *PG) ChooseActing() bool {
	if pg.state != StatePeering && pg.state != StateInactive {
		return false
	}
	if blocked := pg.BlockedIntervals(); len(blocked) > 0 {
		pg.state = StateDown
		return false
	}
	auth, authInfo, ok := FindBestInfo(pg.peerInfo)
	if !ok {
		pg.state = StateDown
		return false
	}
	pg.authShard = auth
	authLog := pg.peerLog[auth]

	current := pg.maps[len(pg.maps)-1]
	pg.acting = pg.acting[:0]
	for _, osd := range current.Acting {
		if pg.contacted[osd] && !pg.peerInfo[osd].Incomplete {
			pg.acting = append(pg.acting, osd)
		}
	}
	if !containsOSD(pg.acting, auth) {
		pg.acting = append(pg.acting, auth)
	}

	pg.upToDate = map[int]bool{auth: true}
	pg.degraded = false
	for osd, info := range pg.peerInfo {
		if osd == auth {
			continue
		}
		divergent, missing := MergeLog(authInfo, authLog, info, pg.peerLog[osd])
		pg.divergent[osd] = divergent
		pg.peerMissing[osd] = BuildMissing(missing, pg.peerLog[osd], authLog)
		if len(divergent) == 0 && len(missing) == 0 {
			pg.upToDate[osd] = true
		} else if containsOSD(pg.acting, osd) {
			pg.degraded = true
		}
	}
	if len(pg.acting) < pg.Size {
		pg.degraded = true
	}

	// The primary adopts the authoritative positions.
	pg.Info.LastUpdate = authInfo.LastUpdate
	pg.Info.LastComplete = authInfo.LastComplete
	pg.Info.LogTail = authInfo.LogTail
	return true
}

// Active runs choose_acting (when still peering) and applies the min_size
// activation gate: the PG goes Active only when at least min_size acting
// members are reachable and not incomplete. With fewer survivors the PG
// stays Inactive and keeps refusing writes. On activation last_epoch_started
// is advanced monotonically to the current epoch.
func (pg *PG) Active() bool {
	if pg.state == StateActive {
		return true
	}
	if pg.state == StateDown {
		return false
	}
	if pg.state == StatePeering || pg.state == StateReset {
		if !pg.ChooseActing() {
			return false
		}
	}
	if n := pg.recoverableCount(); n < pg.MinSize {
		pg.state = StateInactive
		pg.undersized = true
		return false
	} else {
		pg.undersized = n < pg.Size
	}
	if pg.Epoch > pg.lastEpochStarted {
		pg.lastEpochStarted = pg.Epoch
	}
	pg.state = StateActive
	return true
}

// recoverableCount counts acting members that are reachable, not
// incomplete, and either up-to-date or in controlled recovery.
func (pg *PG) recoverableCount() int {
	n := 0
	for _, osd := range pg.acting {
		if pg.contacted[osd] && !pg.peerInfo[osd].Incomplete {
			n++
		}
	}
	return n
}

// Down reports whether the PG is blocked because a maybe_went_rw interval
// cannot be covered; writes and reads must wait rather than risk losing
// acknowledged data.
func (pg *PG) Down() bool { return pg.state == StateDown }

// Undersized reports whether the PG is (or would be) serving with fewer
// than size acting members.
func (pg *PG) Undersized() bool { return pg.undersized }

// Degraded reports whether any acting member still has objects to recover.
func (pg *PG) Degraded() bool { return pg.degraded }

// CanWrite is the min_size write gate: client writes are only admitted on
// an Active PG with at least min_size recoverable acting members.
func (pg *PG) CanWrite() bool {
	return pg.state == StateActive && pg.recoverableCount() >= pg.MinSize
}

// State returns the current state machine state.
func (pg *PG) State() State { return pg.state }

// AuthShard returns the OSD elected as authoritative log shard, or -1.
func (pg *PG) AuthShard() int { return pg.authShard }

// Acting returns the chosen acting set.
func (pg *PG) Acting() []int { return append([]int(nil), pg.acting...) }

// Missing returns the computed Missing set for osd.
func (pg *PG) Missing(osd int) Missing { return pg.peerMissing[osd] }

// Rollback returns the divergent log entries osd must roll back.
func (pg *PG) Rollback(osd int) []LogEntry {
	return append([]LogEntry(nil), pg.divergent[osd]...)
}

// UpToDate reports whether osd needs no recovery.
func (pg *PG) UpToDate(osd int) bool { return pg.upToDate[osd] }

// LastEpochStarted returns the monotonically advancing last_epoch_started.
func (pg *PG) LastEpochStarted() uint32 { return pg.lastEpochStarted }

func containsOSD(set []int, osd int) bool {
	for _, o := range set {
		if o == osd {
			return true
		}
	}
	return false
}
