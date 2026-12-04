// Package swim implements an embeddable SWIM membership engine with the
// Lifeguard extensions: local health awareness, dogpile-aware suspicion and
// the buddy gossip selector.
//
// The core engine is transport independent and deterministic when driven by
// a virtual Clock. Production deployments can use the UDP transport in
// udp.go or implement Transport with their own control-plane carrier.
package swim

import (
	"fmt"
	"sort"
	"time"
)

// State is the local membership state of a member.
type State uint8

const (
	StateUnknown State = 0
	// StateAlive means the member is currently considered reachable.
	StateAlive State = 1
	// StateSuspect means probes failed but the suspicion grace period has not
	// expired. The member may still refute the accusation.
	StateSuspect State = 2
	// StateDead means the suspicion timer expired without a valid refutation.
	StateDead State = 3
	// StateLeft means the member voluntarily left the cluster.
	StateLeft State = 4
)

// String returns the canonical protocol name.
func (s State) String() string {
	switch s {
	case StateAlive:
		return "Alive"
	case StateSuspect:
		return "Suspect"
	case StateDead:
		return "Dead"
	case StateLeft:
		return "Left"
	default:
		return "Unknown"
	}
}

// Valid reports whether s is a protocol state.
func (s State) Valid() bool {
	return s >= StateAlive && s <= StateLeft
}

// ParseState parses a canonical state name.
func ParseState(value string) (State, error) {
	switch value {
	case "Alive":
		return StateAlive, nil
	case "Suspect":
		return StateSuspect, nil
	case "Dead":
		return StateDead, nil
	case "Left":
		return StateLeft, nil
	default:
		return StateUnknown, fmt.Errorf("swim: unknown state %q", value)
	}
}

// Member is the locally stored membership record.
type Member struct {
	ID          string    `json:"id"`
	Addr        string    `json:"addr,omitempty"`
	Incarnation uint64    `json:"incarnation"`
	State       State     `json:"state"`
	LastContact time.Time `json:"last_contact"`
}

// Clone returns a copy safe for callers to mutate.
func (m Member) Clone() Member { return m }

// Update is one infection-style membership rumor. Reporter is the independent
// node that originally created the Suspect/Dead/Alive transition. It is used
// by dogpile confirmation counting so forwarded copies do not look like new
// independent accusers.
type Update struct {
	ID          string `json:"id"`
	Incarnation uint64 `json:"incarnation"`
	State       State  `json:"state"`
	Reporter    string `json:"reporter,omitempty"`
}

// CompareUpdates orders rumors by the incarnation/state conflict rule.
// It returns -1 when a is older, 0 when equivalent and 1 when a is newer.
func CompareUpdates(a, b Update) int {
	if a.Incarnation != b.Incarnation {
		if a.Incarnation < b.Incarnation {
			return -1
		}
		return 1
	}
	return compareStateRank(a.State, b.State)
}

func compareStateRank(a, b State) int {
	ra := stateRank(a)
	rb := stateRank(b)
	if ra < rb {
		return -1
	}
	if ra > rb {
		return 1
	}
	return 0
}

// stateRank implements the same-incarnation precedence required by SWIM:
// Dead > Suspect > Alive. Left is a terminal voluntary transition and therefore
// also outranks an ordinary failure state at the same incarnation; a later
// incarnation (for example a rejoining node) always replaces it.
func stateRank(s State) int {
	switch s {
	case StateAlive:
		return 1
	case StateSuspect:
		return 2
	case StateDead:
		return 3
	case StateLeft:
		return 4
	default:
		return 0
	}
}

// MergeMember applies the SWIM conflict rule and reports whether current changed.
// Higher incarnation always wins. At equal incarnation, Dead > Suspect > Alive
// (with Left treated as terminal as described by stateRank).
func MergeMember(current Member, update Update) (Member, bool) {
	if update.Incarnation < current.Incarnation {
		return current, false
	}
	if update.Incarnation > current.Incarnation {
		next := current
		next.Incarnation = update.Incarnation
		next.State = update.State
		return next, true
	}
	if stateRank(update.State) > stateRank(current.State) {
		next := current
		next.State = update.State
		return next, true
	}
	return current, false
}

// MessageType identifies a SWIM/Lifeguard protocol message.
type MessageType uint8

const (
	MessagePing MessageType = iota + 1
	MessageAck
	MessagePingReq
	MessageRelayAck
	MessageGossip
)

// String returns the protocol message name.
func (t MessageType) String() string {
	switch t {
	case MessagePing:
		return "Ping"
	case MessageAck:
		return "Ack"
	case MessagePingReq:
		return "PingReq"
	case MessageRelayAck:
		return "RelayAck"
	case MessageGossip:
		return "Gossip"
	default:
		return "Unknown"
	}
}

// Message is the wire and in-process protocol envelope. All carrier messages
// may contain a bounded batch of piggybacked updates.
type Message struct {
	Type              MessageType `json:"type"`
	From              string      `json:"from"`
	To                string      `json:"to"`
	Seq               uint64      `json:"seq"`
	SenderIncarnation uint64      `json:"sender_incarnation,omitempty"`
	Target            string      `json:"target,omitempty"`
	RelayTo           string      `json:"relay_to,omitempty"`
	RelayOriginSeq    uint64      `json:"relay_origin_seq,omitempty"`
	OK                bool        `json:"ok,omitempty"`
	Updates           []Update    `json:"updates,omitempty"`
}

// EventType identifies an observable engine event.
type EventType string

const (
	EventMemberChanged    EventType = "member_changed"
	EventSuspectDeclared  EventType = "suspect_declared"
	EventDeadDeclared     EventType = "dead_declared"
	EventSelfRefuted      EventType = "self_refuted"
	EventProbeTimeout     EventType = "probe_timeout"
	EventSuspectConfirmed EventType = "suspect_confirmed"
	EventHealthChanged    EventType = "health_changed"
)

// Event is a read-only observation emitted after one deterministic Step.
type Event struct {
	Type        EventType
	Time        time.Time
	NodeID      string
	State       State
	Incarnation uint64
	Reporter    string
	Confirmers  int
	HealthScore float64
	Multiplier  float64
	Timeout     time.Duration
	Detail      string
}

// Stats is a point-in-time copy of engine counters and health.
type Stats struct {
	ProbesStarted     uint64
	DirectTimeouts    uint64
	IndirectTimeouts  uint64
	AcksReceived      uint64
	PingReqsReceived  uint64
	RelayAcksReceived uint64
	MessagesReceived  uint64
	MessagesSent      uint64
	SendErrors        uint64
	SuspectDeclared   uint64
	DeadDeclared      uint64
	SelfRefutations   uint64
	HealthScore       float64
	HealthMultiplier  float64
	QueueDepth        int
	HealthTimeouts    uint64
	HealthRefutations uint64
	LateProbes        uint64
	ProbeSuccesses    uint64
}

// sortedIDs is a small helper for deterministic snapshots and iteration.
func sortedIDs(members map[string]*Member) []string {
	ids := make([]string, 0, len(members))
	for id := range members {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	return ids
}
