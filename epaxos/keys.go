package epaxos

// Key is a strict key-value conflict coordinate. Namespace separates tables,
// stores, or control-plane domains; Name is the exact key inside that domain.
type Key struct {
	Namespace string
	Name      string
}

// String renders a namespaced key.
func (k Key) String() string {
	if k.Namespace == "" {
		return k.Name
	}
	return k.Namespace + "/" + k.Name
}

// KeyValue is one write inside a command.
type KeyValue struct {
	Key   Key
	Value string
}

// Command is the replicated write command gamma.
//
// Keys is the authoritative conflict set. Writes is the payload applied by
// the bundled KVStateMachine; Payload is opaque to the consensus layer and
// may be used by an external state machine.
type Command struct {
	ID      string
	Keys    []Key
	Writes  []KeyValue
	Payload any
}

// NewKVCommand creates a command whose conflict keys are exactly the keys
// touched by its writes.
func NewKVCommand(id string, writes ...KeyValue) *Command {
	keys := make([]Key, 0, len(writes))
	for _, write := range writes {
		keys = append(keys, write.Key)
	}
	return &Command{ID: id, Keys: keys, Writes: writes}
}

// ConflictKeys returns a defensive copy of the command's conflict keys.
func (c *Command) ConflictKeys() []Key {
	if c == nil {
		return nil
	}
	return append([]Key(nil), c.Keys...)
}

func cloneCommand(command *Command) *Command {
	if command == nil {
		return nil
	}
	clone := *command
	clone.Keys = append([]Key(nil), command.Keys...)
	clone.Writes = append([]KeyValue(nil), command.Writes...)
	return &clone
}

// ConflictDetector is the strict conflict boundary required by EPaxos.
//
// Implementations must be deterministic: the same pair of commands must
// produce the same answer on every replica. KeySetConflictDetector is the
// exact-key implementation used by the package tests.
type ConflictDetector interface {
	// ConflictKeys returns the keys whose overlap defines a conflict.
	ConflictKeys(command *Command) []Key

	// Conflicts reports whether two commands interfere and therefore need a
	// dependency edge.
	Conflicts(left, right *Command) bool
}

// KeySetConflictDetector detects conflicts by exact Key intersection.
// Two commands conflict when they touch the same Namespace/Name pair.
type KeySetConflictDetector struct{}

// ConflictKeys implements ConflictDetector.
func (KeySetConflictDetector) ConflictKeys(command *Command) []Key {
	return command.ConflictKeys()
}

// Conflicts implements ConflictDetector.
func (KeySetConflictDetector) Conflicts(left, right *Command) bool {
	return KeysIntersect(left.ConflictKeys(), right.ConflictKeys())
}

// ConflictFunc adapts a function to ConflictDetector. It is useful for
// range-based or domain-specific conflict rules in tests and embedders.
type ConflictFunc func(left, right *Command) bool

// ConflictKeys implements ConflictDetector by returning left.Keys; the
// adapted function is responsible for the actual policy.
func (f ConflictFunc) ConflictKeys(command *Command) []Key {
	return command.ConflictKeys()
}

// Conflicts implements ConflictDetector.
func (f ConflictFunc) Conflicts(left, right *Command) bool {
	return f(left, right)
}

// KeysIntersect reports whether two key sets contain the same Key.
func KeysIntersect(left, right []Key) bool {
	if len(left) == 0 || len(right) == 0 {
		return false
	}
	rightSet := make(map[Key]struct{}, len(right))
	for _, key := range right {
		rightSet[key] = struct{}{}
	}
	for _, key := range left {
		if _, ok := rightSet[key]; ok {
			return true
		}
	}
	return false
}

func keysEqual(left, right []Key) bool {
	if len(left) != len(right) {
		return false
	}
	leftSet := make(map[Key]int, len(left))
	for _, key := range left {
		leftSet[key]++
	}
	for _, key := range right {
		leftSet[key]--
		if leftSet[key] < 0 {
			return false
		}
	}
	return true
}

func writesEqual(left, right []KeyValue) bool {
	if len(left) != len(right) {
		return false
	}
	for i := range left {
		if left[i] != right[i] {
			return false
		}
	}
	return true
}
