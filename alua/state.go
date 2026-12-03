// Package alua implements a host-side ALUA (Asymmetric Logical Unit Access)
// multipath state machine together with an ordered in-flight I/O retry queue
// for enterprise block storage links (Fibre Channel / iSCSI).
//
// The package depends only on the Go standard library. The data-plane and
// control-plane transport (SCSI commands, iSCSI sessions, FC paths) is
// isolated behind the Backend interface, so the same state machine can be
// driven by a real kernel/user-space transport or by a deterministic test
// double.
//
// Routing follows the ALUA priority hierarchy strictly:
//
//	Active/Optimized  >  Active/Non-Optimized  >  (queue / STPG failover)
//	Standby paths never receive normal business reads or writes;
//	Unavailable/Transitioning port groups make the scheduler queue briefly
//	instead of declaring the path permanently dead.
package alua

import (
	"context"
	"errors"
	"fmt"
)

// State is the ALUA access state of a target port group. The numeric values
// match the status codes returned by SCSI REPORT TARGET PORT GROUPS / the
// ALUA state field.
type State uint8

const (
	// StateOptimized is Active/Optimized (0x00): the preferred controller
	// services the LUN with the best path.
	StateOptimized State = 0x00
	// StateNonOptimized is Active/Non-Optimized (0x10): the port group is
	// active and can service I/O, but at a performance penalty. It is used
	// only after every Optimized path is unusable.
	StateNonOptimized State = 0x10
	// StateStandby is Standby (0x20): the controller is not actively
	// servicing the LUN. Normal business I/O must never be dispatched here;
	// the host must request a STPG transition first.
	StateStandby State = 0x20
	// StateUnavailable is Unavailable (0x30): the port group cannot service
	// the LUN (e.g. controller offline).
	StateUnavailable State = 0x30
	// StateTransitioning is Transitioning (0x40): the port group is moving
	// between ALUA states. I/O is queued briefly while convergence is waited
	// for rather than treated as a permanent failure.
	StateTransitioning State = 0x40
	// StateUnknown is used when no ALUA state has been reported.
	StateUnknown State = 0xFF
)

// String returns the canonical Multipathd/ALUA label for the state.
func (s State) String() string {
	switch s {
	case StateOptimized:
		return "Active/Optimized"
	case StateNonOptimized:
		return "Active/Non-Optimized"
	case StateStandby:
		return "Standby"
	case StateUnavailable:
		return "Unavailable"
	case StateTransitioning:
		return "Transitioning"
	case StateUnknown:
		return "Unknown"
	default:
		return fmt.Sprintf("Unknown(0x%02x)", uint8(s))
	}
}

// WireCode returns the raw ALUA status byte on the wire.
func (s State) WireCode() byte { return byte(s) }

// RouteTier identifies the priority tier a request was routed to.
type RouteTier uint8

const (
	// TierNone means no path was selected (request is queued or failed).
	TierNone RouteTier = 0
	// TierOptimized is the highest-priority routing tier.
	TierOptimized RouteTier = 1
	// TierNonOptimized is the fallback tier used only when no Optimized
	// path is available.
	TierNonOptimized RouteTier = 2
)

// String returns a human-readable tier name.
func (t RouteTier) String() string {
	switch t {
	case TierOptimized:
		return "optimized"
	case TierNonOptimized:
		return "non-optimized"
	default:
		return "none"
	}
}

// Exported routing decision reasons.
const (
	// ReasonOptimized means an Active/Optimized path was selected.
	ReasonOptimized = "optimized"
	// ReasonNonOptimized means all Optimized paths were unusable and an
	// Active/Non-Optimized path was selected.
	ReasonNonOptimized = "non-optimized-fallback"
	// ReasonTransitioning means only Unavailable/Transitioning groups were
	// seen; the request stays queued for a short convergence grace period.
	ReasonTransitioning = "transitioning-or-unavailable"
	// ReasonStandby means only Standby groups are reachable; an explicit
	// STPG promotion is required before any normal I/O may be sent.
	ReasonStandby = "standby-requires-stpg"
	// ReasonNoPath means no link-up path exists at all.
	ReasonNoPath = "no-link-up-path"
)

// Operation is the block operation carried by a Request.
type Op uint8

const (
	// OpRead is a block read.
	OpRead Op = 1
	// OpWrite is a block write.
	OpWrite Op = 2
)

// String returns the operation name.
func (o Op) String() string {
	switch o {
	case OpRead:
		return "read"
	case OpWrite:
		return "write"
	default:
		return fmt.Sprintf("op(%d)", uint8(o))
	}
}

// Sentinel errors returned by the package and expected from Backend
// implementations. Backends should wrap these (or return the typed errors
// below) so Classify can drive retry/failover behavior.
var (
	// ErrInvalidRequest indicates a malformed Request or PathConfig.
	ErrInvalidRequest = errors.New("alua: invalid request or configuration")
	// ErrClosed is returned after the Manager has been closed.
	ErrClosed = errors.New("alua: manager closed")
	// ErrNoPath is returned when no path/port group can be selected.
	ErrNoPath = errors.New("alua: no usable path")
	// ErrStandbyForbidden documents the invariant that normal business I/O
	// is never dispatched to a Standby port group.
	ErrStandbyForbidden = errors.New("alua: refusing normal I/O to Standby port group")
	// ErrAllPathsUnavailable is the terminal condition when every path is
	// unusable and the queue timeout has elapsed.
	ErrAllPathsUnavailable = errors.New("alua: all paths unavailable")
	// ErrQueueTimeout is returned when a request waits in the retry queue
	// longer than Config.QueueTimeout without a routable path.
	ErrQueueTimeout = errors.New("alua: I/O queue timeout waiting for usable ALUA path")
	// ErrRetryExhausted is returned when a request exceeds Config.MaxAttempts.
	ErrRetryExhausted = errors.New("alua: request exceeded maximum retry attempts")
	// ErrRetryableTransport marks a recoverable link/transport failure
	// (FC link reset, iSCSI session drop, TCP reset, probe timeout, ...).
	ErrRetryableTransport = errors.New("alua: retryable transport error")
	// ErrALUAStateChanged marks a SCSI Check Condition with Unit Attention
	// / ASC 0x2A / ASCQ 0x06 ("Asymmetric access state changed").
	ErrALUAStateChanged = errors.New("alua: check condition: ALUA asymmetric access state changed")
	// ErrUnitAttention marks any other SCSI Unit Attention check condition
	// (power-on/reset, parameters changed, ...).
	ErrUnitAttention = errors.New("alua: check condition: unit attention")
	// ErrSTPGFailed marks a failed SET TARGET PORT GROUPS command.
	ErrSTPGFailed = errors.New("alua: STPG command failed")
)

// SenseError is a SCSI Check Condition surfaced by a Backend. The fields are
// the normalized sense key and additional sense code/qualifier.
type SenseError struct {
	PathID   string
	SenseKey byte
	ASC      byte
	ASCQ     byte
	Detail   string
}

// NewALUAStateChangedSense builds the canonical "ALUA state changed" check
// condition (Sense Key 0x06 Unit Attention, ASC 0x2A, ASCQ 0x06).
func NewALUAStateChangedSense(pathID string) *SenseError {
	return &SenseError{PathID: pathID, SenseKey: 0x06, ASC: 0x2A, ASCQ: 0x06,
		Detail: "asymmetric access state changed"}
}

// Error implements error.
func (e *SenseError) Error() string {
	if e == nil {
		return "alua: sense error"
	}
	return fmt.Sprintf("alua: check condition path=%s sense-key=0x%02x asc=0x%02x ascq=0x%02x %s",
		e.PathID, e.SenseKey, e.ASC, e.ASCQ, e.Detail)
}

// Unwrap classifies the sense data onto the package sentinels.
func (e *SenseError) Unwrap() error {
	switch {
	case e.SenseKey == 0x06 && e.ASC == 0x2A && e.ASCQ == 0x06:
		return ErrALUAStateChanged
	case e.SenseKey == 0x06:
		return ErrUnitAttention
	default:
		return nil
	}
}

// TransportError wraps a retryable data-plane/link failure for a path.
// Use NewTransportError to construct one; the wrapped cause is preserved via
// Unwrap.
type TransportError struct {
	PathID string
	Op     string
	Err    error
}

// NewTransportError builds a classified retryable transport error. The cause
// may be a raw net/OS error or any error describing the link failure.
func NewTransportError(pathID, op string, cause error) *TransportError {
	return &TransportError{PathID: pathID, Op: op,
		Err: fmt.Errorf("%w: %v", ErrRetryableTransport, cause)}
}

// Error implements error.
func (e *TransportError) Error() string {
	if e == nil {
		return "alua: transport error"
	}
	return fmt.Sprintf("alua: transport error on path %s (%s): %v", e.PathID, e.Op, e.Err)
}

// Unwrap exposes the classified sentinel chain.
func (e *TransportError) Unwrap() error { return e.Err }

// FailureClass is the manager's classification of a dispatch failure.
type FailureClass int

const (
	// ClassFatal is a non-retryable error (e.g. illegal request, media error
	// that the backend classified as permanent).
	ClassFatal FailureClass = iota
	// ClassTransport is a retryable transport/link error.
	ClassTransport
	// ClassALUAChange is the ALUA state-changed Check Condition.
	ClassALUAChange
	// ClassUnitAttention is another Unit Attention condition.
	ClassUnitAttention
	// ClassCanceled is request/context cancellation or deadline expiry.
	ClassCanceled
)

// String returns the class name.
func (c FailureClass) String() string {
	switch c {
	case ClassTransport:
		return "retryable-transport"
	case ClassALUAChange:
		return "alua-state-changed"
	case ClassUnitAttention:
		return "unit-attention"
	case ClassCanceled:
		return "canceled"
	default:
		return "fatal"
	}
}

// TriggersFailover reports whether the class must coalesce into an explicit
// STPG failover/switch cycle and replay of unacknowledged requests.
func (c FailureClass) TriggersFailover() bool {
	return c == ClassTransport || c == ClassALUAChange || c == ClassUnitAttention
}

// Classify maps a backend error to a FailureClass. Unknown errors are treated
// as fatal so a misbehaving transport cannot drive an infinite retry loop.
func Classify(err error) FailureClass {
	if err == nil {
		return ClassFatal
	}
	if errors.Is(err, context.Canceled) || errors.Is(err, context.DeadlineExceeded) {
		return ClassCanceled
	}
	var sense *SenseError
	if errors.As(err, &sense) {
		switch {
		case errors.Is(err, ErrALUAStateChanged):
			return ClassALUAChange
		case sense.SenseKey == 0x06:
			return ClassUnitAttention
		default:
			return ClassFatal
		}
	}
	var transport *TransportError
	if errors.As(err, &transport) || errors.Is(err, ErrRetryableTransport) {
		return ClassTransport
	}
	return ClassFatal
}
