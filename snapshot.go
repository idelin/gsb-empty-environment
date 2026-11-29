package kraft

import (
	"bytes"
	"fmt"
)

// CreateSnapshot creates a snapshot through the current high watermark. The
// snapshot carries the latest committed VotersRecord effective at that offset.
func (replica *Replica) CreateSnapshot(data []byte) (Snapshot, error) {
	replica.mu.RLock()
	highWatermark := replica.highWatermark
	replica.mu.RUnlock()
	return replica.CreateSnapshotAt(highWatermark, data)
}

// CreateSnapshotAt creates a snapshot through offset. The offset must be
// committed and must not precede the replica's installed snapshot.
func (replica *Replica) CreateSnapshotAt(offset Offset, data []byte) (Snapshot, error) {
	replica.mu.Lock()
	defer replica.mu.Unlock()

	if offset < NoOffset {
		return Snapshot{}, newError(CodeInvalidArgument, "snapshot offset must be >= -1")
	}
	if offset > replica.highWatermark {
		return Snapshot{}, newError(CodeInvalidArgument, fmt.Sprintf("snapshot offset %d is above high watermark %d", offset, replica.highWatermark))
	}
	if offset > replica.log.end() {
		return Snapshot{}, newError(CodeInvalidArgument, "snapshot offset is beyond the log end")
	}
	if replica.snapshot != nil && offset < replica.snapshot.Offset {
		return Snapshot{}, newError(CodeStaleSnapshot, "snapshot offset precedes the installed snapshot")
	}

	snapshot := Snapshot{
		Offset:       offset,
		Epoch:        replica.epochAtOrZeroLocked(offset),
		Voters:       replica.configAtLocked(offset),
		VotersOffset: replica.voterOffsetAtLocked(offset),
		Data:         append([]byte(nil), data...),
	}
	if err := snapshot.Validate(); err != nil {
		return Snapshot{}, err
	}
	return snapshot, nil
}

// InstallSnapshot atomically installs a snapshot.
//
// If the local log already contains the snapshot point with the same epoch and
// configuration, the matching suffix is retained and rebased. Otherwise the old
// log is discarded and replaced by a log whose first offset is snapshot.Offset+1.
func (replica *Replica) InstallSnapshot(snapshot Snapshot) error {
	replica.mu.Lock()
	defer replica.mu.Unlock()

	if err := snapshot.Validate(); err != nil {
		return err
	}
	if replica.snapshot != nil && snapshot.Offset < replica.snapshot.Offset {
		return newError(
			CodeStaleSnapshot,
			fmt.Sprintf("snapshot offset %d is older than installed snapshot %d", snapshot.Offset, replica.snapshot.Offset),
		)
	}

	if replica.snapshot != nil && replica.snapshot.Offset == snapshot.Offset {
		if replica.snapshot.Epoch != snapshot.Epoch ||
			!replica.snapshot.Voters.Equal(snapshot.Voters) ||
			!bytes.Equal(replica.snapshot.Data, snapshot.Data) {
			return newError(CodeSnapshotMismatch, "snapshot conflicts with the installed snapshot at the same offset")
		}
		return nil
	}

	var retained []LogEntry
	retainSuffix := false
	if entry, exists := replica.log.entryAt(snapshot.Offset); exists {
		if entry.Epoch != snapshot.Epoch {
			if snapshot.Offset <= replica.highWatermark {
				return newError(CodeSnapshotMismatch, "snapshot epoch conflicts with committed local log")
			}
		} else if replica.configAtLocked(snapshot.Offset).Equal(snapshot.Voters) {
			retained = replica.log.suffixFrom(snapshot.Offset + 1)
			retainSuffix = true
		} else if snapshot.Offset <= replica.highWatermark {
			return newError(CodeSnapshotMismatch, "snapshot voter set conflicts with committed local configuration")
		}
	}

	if !retainSuffix && snapshot.Offset < replica.highWatermark {
		return newError(
			CodeStaleSnapshot,
			fmt.Sprintf("snapshot offset %d is below local high watermark %d", snapshot.Offset, replica.highWatermark),
		)
	}

	installed := snapshot.Clone()
	replica.snapshot = &installed
	replica.baseVoters = snapshot.Voters.Clone()
	replica.log = writeAheadLog{
		base:    snapshot.Offset + 1,
		entries: retained,
	}
	if snapshot.Offset > replica.highWatermark {
		replica.highWatermark = snapshot.Offset
	}
	if snapshot.Epoch > replica.epoch {
		replica.epoch = snapshot.Epoch
		replica.hasVoted = false
		replica.votedFor = 0
	}
	replica.role = replica.roleForConfigLocked()
	replica.hasLeader = false
	replica.leader = 0
	replica.electionNext = false
	replica.removingSelf = false
	replica.removeOffset = NoOffset
	replica.match = make(map[NodeID]Offset)
	replica.next = make(map[NodeID]Offset)
	replica.observations = make(map[NodeID]observation)
	replica.votes = make(map[NodeID]bool)
	return nil
}

// NewReplicaFromSnapshot constructs a replica by restoring snapshot state.
func NewReplicaFromSnapshot(id NodeID, snapshot Snapshot, options ...Option) (*Replica, error) {
	replica := NewReplica(id, VoterSet{}, options...)
	if err := replica.InstallSnapshot(snapshot); err != nil {
		return nil, err
	}
	return replica, nil
}

// InstalledSnapshot returns a copy of the currently installed snapshot.
func (replica *Replica) InstalledSnapshot() (Snapshot, bool) {
	replica.mu.RLock()
	defer replica.mu.RUnlock()
	if replica.snapshot == nil {
		return Snapshot{}, false
	}
	return replica.snapshot.Clone(), true
}

func (replica *Replica) epochAtOrZeroLocked(offset Offset) Epoch {
	epoch, exists := replica.epochAtLocked(offset)
	if !exists {
		return 0
	}
	return epoch
}
