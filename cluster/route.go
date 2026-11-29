package cluster

import (
	"errors"
	"fmt"
)

// RouteType classifies a redirect returned instead of executing a command.
type RouteType int

const (
	// RouteMoved means the slot is permanently served by another node;
	// clients should update their slot table.
	RouteMoved RouteType = iota + 1
	// RouteAsk means the slot is migrating and this specific key lives on
	// the target; clients must retry once with ASKING on the target and
	// must NOT update their slot table.
	RouteAsk
	// RouteTryAgain means a multi-key command hit a slot mid-migration
	// with keys split between source and target; retry later.
	RouteTryAgain
)

func (t RouteType) String() string {
	switch t {
	case RouteMoved:
		return "MOVED"
	case RouteAsk:
		return "ASK"
	case RouteTryAgain:
		return "TRYAGAIN"
	}
	return "UNKNOWN"
}

// Redirect is the error returned when a command cannot be served locally.
type Redirect struct {
	Type   RouteType
	Slot   uint16
	NodeID string // node the client is redirected to (empty for TRYAGAIN)
	Addr   string
}

func (r *Redirect) Error() string {
	if r.Type == RouteTryAgain {
		return fmt.Sprintf("TRYAGAIN slot %d is being migrated", r.Slot)
	}
	return fmt.Sprintf("%s %d %s", r.Type, r.Slot, r.Addr)
}

// ErrCrossSlot is returned when a multi-key command spans several slots.
var ErrCrossSlot = errors.New("CROSSSLOT keys in request don't hash to the same slot")

// Op is a keyspace command.
type Op int

const (
	OpGet Op = iota
	OpSet
	OpDel
	OpMGet
	OpMSet
)

// Command is a routed keyspace operation.
type Command struct {
	Op   Op
	Keys []string
	Vals []string // SET: one value; MSET: one value per key
}

// Get builds a GET command.
func Get(key string) Command { return Command{Op: OpGet, Keys: []string{key}} }

// Set builds a SET command.
func Set(key, val string) Command {
	return Command{Op: OpSet, Keys: []string{key}, Vals: []string{val}}
}

// Del builds a DEL command.
func Del(keys ...string) Command { return Command{Op: OpDel, Keys: keys} }

// MGet builds an MGET command.
func MGet(keys ...string) Command { return Command{Op: OpMGet, Keys: keys} }

// MSet builds an MSET command from alternating keys and values.
func MSet(kv ...string) Command {
	cmd := Command{Op: OpMSet}
	for i := 0; i+1 < len(kv); i += 2 {
		cmd.Keys = append(cmd.Keys, kv[i])
		cmd.Vals = append(cmd.Vals, kv[i+1])
	}
	return cmd
}

func (c Command) validate() error {
	if len(c.Keys) == 0 {
		return errors.New("cluster: command has no keys")
	}
	switch c.Op {
	case OpGet:
		if len(c.Keys) != 1 {
			return errors.New("cluster: GET takes exactly one key")
		}
	case OpSet:
		if len(c.Keys) != 1 || len(c.Vals) != 1 {
			return errors.New("cluster: SET takes one key and one value")
		}
	case OpMSet:
		if len(c.Vals) != len(c.Keys) {
			return errors.New("cluster: MSET needs one value per key")
		}
	}
	return nil
}

// Reply is the result of a locally executed command.
type Reply struct {
	Values []string // GET/MGET values (index-aligned with Exists)
	Exists []bool   // whether each requested key was present
	Count  int      // DEL: number of keys removed
}

// Session models a client connection; ASKING is a one-shot flag valid for
// exactly the next command, mirroring Redis connection state.
type Session struct {
	asking bool
}

// Asking marks the next command on this session as allowed to touch an
// IMPORTING slot on the target node. The flag is consumed by the next
// executed command, whatever its outcome.
func (s *Session) Asking() { s.asking = true }

func (s *Session) consumeAsking() bool {
	a := s.asking
	s.asking = false
	return a
}
