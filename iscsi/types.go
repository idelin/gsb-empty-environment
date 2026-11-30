package iscsi

import (
	"errors"
	"time"
)

// Sentinel errors returned by the session core. Per RFC 7143, PDUs carrying
// a CmdSN that is a duplicate, expired, or beyond MaxCmdSN must be silently
// discarded; the errors below are returned to the transport layer for
// logging/metrics and never mutate session state.
var (
	// ErrDuplicateCmdSN: CmdSN is older than ExpCmdSN or already queued.
	ErrDuplicateCmdSN = errors.New("iscsi: duplicate or expired CmdSN, PDU silently discarded")
	// ErrCmdSNOutsideWindow: CmdSN exceeds MaxCmdSN.
	ErrCmdSNOutsideWindow = errors.New("iscsi: CmdSN beyond MaxCmdSN, PDU silently discarded")
	// ErrUnknownConnection: no connection with the given CID in the session.
	ErrUnknownConnection = errors.New("iscsi: unknown connection CID")
	// ErrConnectionNotActive: connection is not in the ACTIVE state.
	ErrConnectionNotActive = errors.New("iscsi: connection is not active")
	// ErrDuplicateConnection: a connection with this CID already exists.
	ErrDuplicateConnection = errors.New("iscsi: duplicate connection CID")
	// ErrUnknownTask: no in-flight task with the given ITT.
	ErrUnknownTask = errors.New("iscsi: unknown task ITT")
	// ErrAllegianceViolation: TASK REASSIGN attempted for a task whose
	// origin connection is still healthy (hijack attempt).
	ErrAllegianceViolation = errors.New("iscsi: allegiance reassignment rejected, origin connection still healthy")
	// ErrTaskNotSuspended: task is not suspended on a failed connection.
	ErrTaskNotSuspended = errors.New("iscsi: task is not suspended awaiting reassignment")
)

// Command is a decoded iSCSI command PDU arriving on any connection of the
// session (SCSI Command, Task Management Request, NOP-Out, ...).
type Command struct {
	CmdSN     uint32 // session-wide command sequence number
	ITT       uint32 // initiator task tag
	CID       uint16 // connection on which the PDU arrived
	Immediate bool   // I flag: bypasses CmdSN ordering, never advances ExpCmdSN
	Payload   []byte // opaque SCSI CDB / TMF payload
}

// Response is a target-generated response PDU retained for ExpStatSN
// acknowledgement and SNACK retransmission.
type Response struct {
	StatSN uint32 // per-connection status sequence number
	ITT    uint32 // initiator task tag this response belongs to
	Data   []byte // opaque response payload
}

// ConnState is the transport state of a session connection.
type ConnState int

const (
	// ConnActive: connection is healthy and carries traffic.
	ConnActive ConnState = iota
	// ConnFailed: connection dropped; its tasks are suspended and await
	// allegiance reassignment within the ERL2 timeout (Time2Wait).
	ConnFailed
	// ConnDropped: connection cleaned up after the recovery timeout.
	ConnDropped
)

func (s ConnState) String() string {
	switch s {
	case ConnActive:
		return "ACTIVE"
	case ConnFailed:
		return "FAILED"
	case ConnDropped:
		return "DROPPED"
	}
	return "UNKNOWN"
}

// TaskState is the lifecycle state of an in-flight SCSI task.
type TaskState int

const (
	// TaskActive: task is executing on its current allegiance connection.
	TaskActive TaskState = iota
	// TaskSuspended: allegiance connection failed; task awaits TASK REASSIGN.
	TaskSuspended
	// TaskAborted: recovery timeout expired; task was aborted and removed.
	TaskAborted
)

func (s TaskState) String() string {
	switch s {
	case TaskActive:
		return "ACTIVE"
	case TaskSuspended:
		return "SUSPENDED"
	case TaskAborted:
		return "ABORTED"
	}
	return "UNKNOWN"
}

// Task is an in-flight SCSI task tracked for ERL2 allegiance reassignment.
type Task struct {
	ITT   uint32    // initiator task tag (session-unique)
	CID   uint16    // connection currently holding task allegiance
	State TaskState // lifecycle state

	// Resume checkpoints: on reassignment, data transfer continues from
	// these sequence numbers instead of restarting the I/O.
	R2TSN  uint32 // next R2T sequence number to issue (target->initiator)
	DataSN uint32 // next Data-In/Data-Out sequence number to exchange

	Reassigned  int       // number of successful allegiance reassignments
	SuspendedAt time.Time // when the task entered TaskSuspended
}
