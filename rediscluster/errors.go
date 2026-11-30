package rediscluster

import (
	"errors"
	"fmt"
)

// RedirectKind discriminates permanent MOVED redirections from one-shot ASK
// redirections issued while a slot is being migrated.
type RedirectKind int

const (
	// RedirectMoved is a permanent redirection: the client must refresh the
	// slot-to-node mapping before retrying.
	RedirectMoved RedirectKind = iota
	// RedirectAsk is a temporary redirection: the client retries exactly once
	// against the target node after issuing ASKING and must not cache it.
	RedirectAsk
)

// RedirectError models a Redis Cluster MOVED/ASK redirection response.
type RedirectError struct {
	Kind RedirectKind
	Slot int
	Addr string
}

// Error renders the canonical on-wire form, e.g. "MOVED 3999 127.0.0.1:6381".
func (e *RedirectError) Error() string {
	if e.Kind == RedirectAsk {
		return fmt.Sprintf("ASK %d %s", e.Slot, e.Addr)
	}
	return fmt.Sprintf("MOVED %d %s", e.Slot, e.Addr)
}

func movedError(slot int, addr string) error {
	return &RedirectError{Kind: RedirectMoved, Slot: slot, Addr: addr}
}

func askError(slot int, addr string) error {
	return &RedirectError{Kind: RedirectAsk, Slot: slot, Addr: addr}
}

// Sentinel errors mirroring Redis Cluster server-side error prefixes and the
// control-plane failures of the in-process simulation.
var (
	ErrCrossSlot   = errors.New("CROSSSLOT Keys in request don't hash to the same slot")
	ErrTryAgain    = errors.New("TRYAGAIN Multiple keys request during rehash and no keys available")
	ErrClusterDown = errors.New("CLUSTERDOWN The cluster is down or the hash slot is not served")
	ErrKeyNotFound = errors.New("NOKEY no such key")

	ErrRedirectLoop      = errors.New("redirect loop exceeded maximum hop count")
	ErrTryAgainExhausted = errors.New("TRYAGAIN retry budget exhausted")

	ErrSlotOutOfRange       = errors.New("hash slot out of range")
	ErrSameNode             = errors.New("source and destination must be different nodes")
	ErrUnknownNode          = errors.New("node is not part of the cluster")
	ErrMigrationActive      = errors.New("slot migration is already active on this node")
	ErrMigrationNotActive   = errors.New("no active MIGRATING/IMPORTING state for slot")
	ErrSlotNotOwnedBySource = errors.New("slot is not owned by the source node")
	ErrInvalidSlotKey       = errors.New("key does not hash to the specified slot")
	ErrEmptyKey             = errors.New("empty key is not allowed")
	ErrUnknownOp            = errors.New("unknown operation type")
	ErrSessionMismatch      = errors.New("session was created for a different node")
)
