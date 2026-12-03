package zab

// MessageType is the Zab protocol message discriminator. The constants use the
// exact protocol names requested by the package contract.
type MessageType string

const (
	// CEPOCH is a participant's current/old epoch observation during Discovery.
	CEPOCH MessageType = "CEPOCH"
	// ACKEPOCH acknowledges the epoch recovery exchange and reports lastZxid.
	ACKEPOCH MessageType = "ACKEPOCH"
	// NEWEPOCH announces the strictly greater new leader epoch boundary.
	NEWEPOCH MessageType = "NEWEPOCH"

	// DIFF incrementally replays missing committed entries.
	DIFF MessageType = "DIFF"
	// TRUNC removes an uncommitted divergent suffix after a common point.
	TRUNC MessageType = "TRUNC"
	// SNAP transfers a complete recovery image.
	SNAP MessageType = "SNAP"
	// UPTODATE indicates that synchronization reached the leader boundary.
	UPTODATE MessageType = "UPTODATE"

	// PROPOSAL carries one ordered transaction to followers.
	PROPOSAL MessageType = "PROPOSAL"
	// ACK confirms durable acceptance of a proposal.
	ACK MessageType = "ACK"
	// COMMIT announces ordered quorum commitment.
	COMMIT MessageType = "COMMIT"
)

// EpochObservation is the state reported by one participant in CEPOCH or
// ACKEPOCH. Digest is optional but useful for exact reconciliation.
type EpochObservation struct {
	NodeID    string
	Epoch     uint32
	LastZXID  ZXID
	LogDigest [32]byte
}

// EpochMessage is one Discovery protocol message.
type EpochMessage struct {
	Type        MessageType
	Observation EpochObservation
}

// ProposalMessage is the ordered Broadcast proposal.
type ProposalMessage struct {
	ZXID    ZXID
	Payload []byte
}

// Type returns PROPOSAL.
func (ProposalMessage) Type() MessageType { return PROPOSAL }

// Entry converts the message to a replicated log entry.
func (m ProposalMessage) Entry() Entry {
	return Entry{ZXID: m.ZXID, Payload: cloneBytes(m.Payload)}
}

// AckMessage acknowledges one proposal from a follower.
type AckMessage struct {
	NodeID string
	ZXID   ZXID
}

// Type returns ACK.
func (AckMessage) Type() MessageType { return ACK }

// CommitMessage announces commitment of one ZXID.
type CommitMessage struct {
	ZXID ZXID
}

// Type returns COMMIT.
func (CommitMessage) Type() MessageType { return COMMIT }
