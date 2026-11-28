package rediscluster

import (
	"errors"
	"fmt"
)

// Redirect kinds returned by Cluster nodes.
const (
	RedirectMOVED = "MOVED"
	RedirectASK   = "ASK"
)

var (
	// ErrNil mirrors redis.Nil: the key does not exist on the node that
	// legitimately served the request.
	ErrNil = errors.New("rediscluster: nil")

	// ErrCrossSlot is returned when a multi-key request references keys that
	// hash to different slots.
	ErrCrossSlot = errors.New("CROSSSLOT Keys in request don't hash to the same slot")

	// ErrTryAgain is returned when a multi-key request hits a slot being
	// migrated with some keys still local and some already moved away.
	ErrTryAgain = errors.New("TRYAGAIN Multiple keys request during rehashing of slot")

	// ErrWrongArguments is returned for empty key lists.
	ErrWrongArguments = errors.New("wrong number of arguments")

	// ErrInvalidSession is returned when a command is bound to an unknown
	// session.
	ErrInvalidSession = errors.New("rediscluster: invalid session")

	// ErrNoSuchKey is returned when MIGRATE targets a key that is not held
	// by the source node.
	ErrNoSuchKey = errors.New("ERR no such key")

	// ErrSlotBusy is returned when a migration is started on a slot that is
	// already MIGRATING or IMPORTING.
	ErrSlotBusy = errors.New("ERR slot is already being migrated")

	// ErrNotMigrating is returned when completing or cancelling a migration
	// that is not in progress.
	ErrNotMigrating = errors.New("ERR slot is not being migrated")

	// ErrStaleEpoch is returned when a slot assignment carries a configEpoch
	// that is not newer than the currently known one.
	ErrStaleEpoch = errors.New("ERR CONFIG EPOCH is stale")

	// ErrMigrationInProgress is returned when a failover is attempted while
	// the master still owns MIGRATING slots.
	ErrMigrationInProgress = errors.New("ERR failover refused while a slot migration is in progress")

	// ErrUnknownNode is returned when an operation references an
	// unregistered node address.
	ErrUnknownNode = errors.New("ERR unknown node")

	// ErrNoNode is returned by the client when no node can be contacted.
	ErrNoNode = errors.New("rediscluster: no node available")

	// ErrMaxRedirects is returned when too many redirections are followed.
	ErrMaxRedirects = errors.New("rediscluster: too many redirections")
)

// RedirectError is implemented by MOVED and ASK errors.
type RedirectError interface {
	error
	RedirectKind() string
	Slot() int
	TargetAddr() string
}

// MovedError is a permanent redirection. Clients must update their slot
// table when they receive it.
type MovedError struct {
	TargetSlot int
	TargetNode string
}

func (e *MovedError) Error() string {
	return fmt.Sprintf("MOVED %d %s", e.TargetSlot, e.TargetNode)
}

// RedirectKind returns RedirectMOVED.
func (e *MovedError) RedirectKind() string { return RedirectMOVED }

// Slot returns the slot whose ownership changed.
func (e *MovedError) Slot() int { return e.TargetSlot }

// TargetAddr returns the address that now serves the slot.
func (e *MovedError) TargetAddr() string { return e.TargetNode }

// AskError is a temporary redirection valid only for the single request that
// triggered it. Clients must not update their slot table.
type AskError struct {
	TargetSlot int
	TargetNode string
}

func (e *AskError) Error() string {
	return fmt.Sprintf("ASK %d %s", e.TargetSlot, e.TargetNode)
}

// RedirectKind returns RedirectASK.
func (e *AskError) RedirectKind() string { return RedirectASK }

// Slot returns the slot being migrated.
func (e *AskError) Slot() int { return e.TargetSlot }

// TargetAddr returns the destination node of the migration.
func (e *AskError) TargetAddr() string { return e.TargetNode }

// ClusterDownError is returned when no owner is known for a slot.
type ClusterDownError struct {
	TargetSlot int
}

func (e *ClusterDownError) Error() string {
	return fmt.Sprintf("CLUSTERDOWN The cluster is down and no owner is known for slot %d", e.TargetSlot)
}

// Slot returns the slot without an owner.
func (e *ClusterDownError) Slot() int { return e.TargetSlot }
