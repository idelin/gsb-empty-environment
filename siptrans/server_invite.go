package siptrans

import (
	"fmt"
	"time"
)

// InviteServerTx is the RFC 3261 Section 17.2.1 INVITE server
// transaction, extended with the RFC 6026 Accepted state:
//
//	Proceeding --2xx from TU--> Accepted (Timer L) --> Terminated
//	    |
//	    +--300-699 from TU--> Completed --ACK--> Confirmed (Timer I) --> Terminated
//
// In Completed, Timer G retransmits the final response (unreliable only,
// doubling from T1 capped at T2) and Timer H bounds the wait for the ACK
// at 64*T1. In Accepted the TU owns 2xx retransmissions, so the
// transaction merely absorbs retransmitted INVITEs until Timer L
// (64*T1) expires.
type InviteServerTx struct {
	baseTx

	timerG *Timer
	timerH *Timer
	timerI *Timer
	timerL *Timer

	intervalG time.Duration
	lastResp  *Message
}

func newInviteServerTx(l *Layer, key Key, req *Message) *InviteServerTx {
	tx := &InviteServerTx{}
	tx.l = l
	tx.key = key
	tx.state = StateProceeding
	tx.req = req
	tx.reliable = req.Via.Reliable()
	tx.intervalG = l.t1
	return tx
}

func (tx *InviteServerTx) start() {
	if tx.l.auto100 {
		tx.lastResp = NewResponse(tx.req, 100, "Trying")
		tx.l.send(tx, tx.lastResp)
	}
	if tx.l.handler != nil {
		tx.l.handler.HandleRequest(tx, tx.req)
	}
}

// receiveRequest handles a retransmitted INVITE.
func (tx *InviteServerTx) receiveRequest(req *Message) {
	switch tx.state {
	case StateProceeding, StateCompleted:
		// Re-send the most recent response.
		if tx.lastResp != nil {
			tx.l.send(tx, tx.lastResp)
		}
	case StateConfirmed, StateAccepted:
		// Absorb: in Confirmed the response is already acknowledged,
		// in Accepted the TU owns 2xx retransmissions (RFC 6026).
	}
}

// Respond hands a TU-generated response to the transaction.
func (tx *InviteServerTx) Respond(resp *Message) error {
	if resp.IsRequest {
		return fmt.Errorf("siptrans: Respond requires a response message")
	}
	if tx.state != StateProceeding {
		return fmt.Errorf("siptrans: cannot respond in state %s", tx.state)
	}
	switch {
	case resp.IsProvisional():
		tx.lastResp = resp
		tx.l.send(tx, resp)
	case resp.IsSuccess():
		tx.lastResp = resp
		tx.l.send(tx, resp)
		tx.state = StateAccepted
		tx.timerL = tx.l.clock.Schedule(64*tx.l.t1, TimerL, tx.onTimerL)
	case resp.IsFailure():
		tx.lastResp = resp
		tx.l.send(tx, resp)
		tx.state = StateCompleted
		if !tx.reliable {
			tx.timerG = tx.l.clock.Schedule(tx.intervalG, TimerG, tx.onTimerG)
		}
		tx.timerH = tx.l.clock.Schedule(64*tx.l.t1, TimerH, tx.onTimerH)
	default:
		return fmt.Errorf("siptrans: invalid status code %d", resp.StatusCode)
	}
	return nil
}

// receiveAck handles the ACK to a non-2xx final response. The layer
// only routes ACKs here while the transaction is Completed.
func (tx *InviteServerTx) receiveAck(req *Message) {
	if tx.state != StateCompleted {
		return
	}
	cancelTimers(tx.timerG, tx.timerH)
	tx.state = StateConfirmed
	d := tx.l.t4
	if tx.reliable {
		d = 0
	}
	tx.timerI = tx.l.clock.Schedule(d, TimerI, tx.onTimerI)
}

func (tx *InviteServerTx) onTimerG() {
	if tx.state != StateCompleted {
		return
	}
	tx.l.send(tx, tx.lastResp)
	tx.intervalG = min(2*tx.intervalG, tx.l.t2)
	tx.timerG = tx.l.clock.Schedule(tx.intervalG, TimerG, tx.onTimerG)
}

func (tx *InviteServerTx) onTimerH() {
	if tx.state != StateCompleted {
		return
	}
	if tx.l.handler != nil {
		tx.l.handler.HandleTimeout(tx, TimerH)
	}
	tx.terminate()
}

func (tx *InviteServerTx) onTimerI() { tx.terminate() }

func (tx *InviteServerTx) onTimerL() { tx.terminate() }

func (tx *InviteServerTx) terminate() {
	if tx.state == StateTerminated {
		return
	}
	tx.state = StateTerminated
	cancelTimers(tx.timerG, tx.timerH, tx.timerI, tx.timerL)
	delete(tx.l.serverTxs, tx.key)
	if tx.l.handler != nil {
		tx.l.handler.HandleTerminated(tx)
	}
}
