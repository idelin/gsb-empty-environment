package zab

import (
	"fmt"
	"math"
	"sort"
	"sync"
)

// DiscoveryConfig configures the Discovery quorum. A zero Quorum means the
// strict majority quorum: ClusterSize/2 + 1.
type DiscoveryConfig struct {
	ClusterSize int
	Quorum      int
}

// QuorumSize validates the configuration and returns the required number of
// distinct epoch participants.
func (c DiscoveryConfig) QuorumSize() (int, error) {
	if c.ClusterSize <= 0 {
		return 0, fmt.Errorf("%w: cluster size must be positive", ErrInvalidArgument)
	}
	if c.Quorum == 0 {
		return MajorityQuorum(c.ClusterSize), nil
	}
	if c.Quorum < 1 || c.Quorum > c.ClusterSize {
		return 0, fmt.Errorf("%w: quorum %d outside cluster size %d", ErrInvalidArgument, c.Quorum, c.ClusterSize)
	}
	return c.Quorum, nil
}

// MajorityQuorum returns the smallest strict-majority participant count.
func MajorityQuorum(clusterSize int) int {
	if clusterSize <= 0 {
		return 0
	}
	return clusterSize/2 + 1
}

// DiscoveryResult is the completed Discovery decision. NewEpoch is the epoch
// boundary ZXID with its low 32 counter bits zero.
type DiscoveryResult struct {
	NewEpochNumber uint32
	NewEpoch       ZXID
	OldMaxEpoch    uint32
	Quorum         int
	Participants   []EpochObservation
	CEpochNodes    []string
	AckEpochNodes  []string
}

// Discovery collects CEPOCH and ACKEPOCH observations until a quorum is
// present and derives the next epoch. It is safe for sequential protocol use;
// its mutex also permits concurrent message delivery.
type Discovery struct {
	mu           sync.Mutex
	config       DiscoveryConfig
	observations map[string]EpochObservation
	kinds        map[string]map[MessageType]bool
}

// NewDiscovery creates a Discovery collector using the majority quorum.
func NewDiscovery(clusterSize int) *Discovery {
	return &Discovery{
		config:       DiscoveryConfig{ClusterSize: clusterSize},
		observations: make(map[string]EpochObservation),
		kinds:        make(map[string]map[MessageType]bool),
	}
}

// NewDiscoveryWithQuorum creates a Discovery collector with an explicit quorum.
func NewDiscoveryWithQuorum(clusterSize, quorum int) (*Discovery, error) {
	cfg := DiscoveryConfig{ClusterSize: clusterSize, Quorum: quorum}
	if _, err := cfg.QuorumSize(); err != nil {
		return nil, err
	}
	return NewDiscoveryWithConfig(cfg), nil
}

// NewDiscoveryWithConfig creates a Discovery collector from a config.
func NewDiscoveryWithConfig(config DiscoveryConfig) *Discovery {
	return &Discovery{
		config:       config,
		observations: make(map[string]EpochObservation),
		kinds:        make(map[string]map[MessageType]bool),
	}
}

// ReceiveCEpoch records a CEPOCH observation.
func (d *Discovery) ReceiveCEpoch(observation EpochObservation) error {
	return d.receive(CEPOCH, observation)
}

// ReceiveAckEpoch records an ACKEPOCH observation.
func (d *Discovery) ReceiveAckEpoch(observation EpochObservation) error {
	return d.receive(ACKEPOCH, observation)
}

// ReceiveMessage records a typed CEPOCH or ACKEPOCH message.
func (d *Discovery) ReceiveMessage(message EpochMessage) error {
	if message.Type != CEPOCH && message.Type != ACKEPOCH {
		return fmt.Errorf("%w: Discovery accepts CEPOCH/ACKEPOCH, got %q", ErrInvalidArgument, message.Type)
	}
	return d.receive(message.Type, message.Observation)
}

func (d *Discovery) receive(kind MessageType, observation EpochObservation) error {
	if observation.NodeID == "" {
		return fmt.Errorf("%w: epoch observation requires NodeID", ErrInvalidArgument)
	}

	d.mu.Lock()
	defer d.mu.Unlock()

	if existing, ok := d.observations[observation.NodeID]; ok && existing != observation {
		return fmt.Errorf("%w: node %q changed report from %+v to %+v", ErrConflictingEpochReport, observation.NodeID, existing, observation)
	}
	d.observations[observation.NodeID] = observation
	if d.kinds[observation.NodeID] == nil {
		d.kinds[observation.NodeID] = make(map[MessageType]bool)
	}
	d.kinds[observation.NodeID][kind] = true
	return nil
}

// ParticipantCount returns the number of distinct reporting nodes.
func (d *Discovery) ParticipantCount() int {
	d.mu.Lock()
	defer d.mu.Unlock()
	return len(d.observations)
}

// QuorumReached reports whether the current distinct participant count meets
// the configured quorum.
func (d *Discovery) QuorumReached() bool {
	quorum, err := d.config.QuorumSize()
	if err != nil {
		return false
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	return len(d.observations) >= quorum
}

// Complete validates the quorum and constructs the next epoch boundary. The
// new epoch number is max(all reported old epochs)+1, so it is strictly
// greater than every participant old epoch and its ZXID counter is zero.
func (d *Discovery) Complete() (DiscoveryResult, error) {
	quorum, err := d.config.QuorumSize()
	if err != nil {
		return DiscoveryResult{}, err
	}

	d.mu.Lock()
	observations := make([]EpochObservation, 0, len(d.observations))
	cepochNodes := make([]string, 0)
	ackNodes := make([]string, 0)
	for nodeID, observation := range d.observations {
		observations = append(observations, observation)
		kinds := d.kinds[nodeID]
		if kinds[CEPOCH] {
			cepochNodes = append(cepochNodes, nodeID)
		}
		if kinds[ACKEPOCH] {
			ackNodes = append(ackNodes, nodeID)
		}
	}
	d.mu.Unlock()

	if len(observations) < quorum {
		return DiscoveryResult{}, fmt.Errorf("%w: received %d distinct epoch reports, need %d", ErrQuorum, len(observations), quorum)
	}

	sort.Slice(observations, func(i, j int) bool { return observations[i].NodeID < observations[j].NodeID })
	sort.Strings(cepochNodes)
	sort.Strings(ackNodes)

	oldMaxEpoch := uint32(0)
	for _, observation := range observations {
		if observation.Epoch > oldMaxEpoch {
			oldMaxEpoch = observation.Epoch
		}
	}
	if oldMaxEpoch == math.MaxUint32 {
		return DiscoveryResult{}, ErrEpochOverflow
	}
	newEpochNumber := oldMaxEpoch + 1

	return DiscoveryResult{
		NewEpochNumber: newEpochNumber,
		NewEpoch:       NewZXID(newEpochNumber, 0),
		OldMaxEpoch:    oldMaxEpoch,
		Quorum:         quorum,
		Participants:   observations,
		CEpochNodes:    cepochNodes,
		AckEpochNodes:  ackNodes,
	}, nil
}

// DiscoverNewEpoch is a one-shot helper for a complete CEPOCH/ACKEPOCH set.
func DiscoverNewEpoch(clusterSize int, messages ...EpochMessage) (DiscoveryResult, error) {
	discovery := NewDiscovery(clusterSize)
	for _, message := range messages {
		if err := discovery.ReceiveMessage(message); err != nil {
			return DiscoveryResult{}, err
		}
	}
	return discovery.Complete()
}

// NextEpochFromReports computes the strict next epoch from raw old epochs.
func NextEpochFromReports(epochs []uint32) (ZXID, uint32, error) {
	var oldMax uint32
	for _, epoch := range epochs {
		if epoch > oldMax {
			oldMax = epoch
		}
	}
	boundary, err := NextEpochBoundary(oldMax)
	if err != nil {
		return InvalidZXID, 0, err
	}
	return boundary, oldMax + 1, nil
}
