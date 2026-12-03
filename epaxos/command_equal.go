package epaxos

import "reflect"

// CommandsEqual compares the protocol-visible identity and payload of two
// commands. Payload uses reflect.DeepEqual because consensus treats it as
// opaque data.
func CommandsEqual(left, right *Command) bool {
	if left == nil || right == nil {
		return left == right
	}
	return left.ID == right.ID &&
		keysEqual(left.Keys, right.Keys) &&
		writesEqual(left.Writes, right.Writes) &&
		reflect.DeepEqual(left.Payload, right.Payload)
}
