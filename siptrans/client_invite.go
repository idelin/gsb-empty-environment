package siptrans

import "time"

// InviteClientTx is the RFC 3261 Section 17.1.1 INVITE client
// transaction, extended with the RFC 6026 Accepted state:
//
//	Calling --1xx--> Proceeding --2xx--> Accepted (Timer M) --> Terminated
//	    |                |
//	    +--300-699--> Completed (Timer D) --> Terminated
//
// Timer A retransmits the INVITE (unreliable only, doubling from T1),
// Timer B bounds the Calling/Proceeding states at 64*T1.
type InviteClientTx struct {
	baseTx

	timerA *Timer
	timerB *Timer
	timerC *Timer
	timerD *Timer
	timerM *Timer

	intervalA time.Duration
	ack       *Message
}

func newInviteClientTx(l *Layer, key Key, req *Message) *InviteClientTx {
	tx := &InviteClientTx{}
	tx.l = l
	tx.key = key
	tx.state = StateCalling
	tx.req = req
	tx.reliable = req.Via.Reliable()
	tx.intervalA = l.t1
	return tx
}

func (tx *InviteClientTx) start() {
	tx.l.send(tx, tx.req)
	if !tx.reliable {
		tx.timerA = tx.l.clock.Schedule(tx.intervalA, TimerA, tx.onTimerA)
	}
	tx.timerB = tx.l.clock.Schedule(64*tx.l.t1, TimerB, tx.onTimerB)
	if tx.l.timerC > 0 {
		tx.timerC = tx.l.clock.Schedule(tx.l.timerC, TimerC, tx.onTimerC)
	}
}

func (tx *InviteClientTx) receiveResponse(resp *Message) {
	switch tx.state {
	case StateCalling, StateProceeding:
		switch {
		case resp.IsProvisional():
			// 1xx: stop retransmitting the INVITE, keep waiting.
			tx.state = StateProceeding
			tx.timerA.Cancel()
			tx.passResponse(resp)
		case resp.IsSuccess():
			// RFC 6026: enter Accepted instead of destroying the
			// transaction, so forked/retransmitted 2xx responses are
			// absorbed and passed to the TU until Timer M expires.
			tx.enterAccepted(resp)
		case resp.IsFailure():
			tx.enterCompleted(resp)
		}
	case StateAccepted:
		// Absorb everything; forward only 2xx retransmissions to the TU.
		if resp.IsSuccess() {
			tx.passResponse(resp)
		}
	case StateCompleted:
		// A retransmitted non-2xx final response triggers an ACK
		// retransmission (RFC 3261 17.1.1.3).
		if resp.IsFailure() && tx.ack != nil {
			tx.l.send(tx, tx.ack)
		}
	}
}

func (tx *InviteClientTx) enterAccepted(resp *Message) {
	cancelTimers(tx.timerA, tx.timerB, tx.timerC)
	tx.state = StateAccepted
	tx.passResponse(resp)
	tx.timerM = tx.l.clock.Schedule(64*tx.l.t1, TimerM, tx.onTimerM)
}

func (tx *InviteClientTx) enterCompleted(resp *Message) {
	cancelTimers(tx.timerA, tx.timerB, tx.timerC)
	tx.ack = BuildAck(tx.req)
	tx.l.send(tx, tx.ack)
	tx.state = StateCompleted
	tx.passResponse(resp)
	d := tx.l.timerD
	if tx.reliable {
		d = 0
	}
	tx.timerD = tx.l.clock.Schedule(d, TimerD, tx.onTimerD)
}

func (tx *InviteClientTx) passResponse(resp *Message) {
	if tx.l.handler != nil {
		tx.l.handler.HandleResponse(tx, resp)
	}
}

func (tx *InviteClientTx) onTimerA() {
	if tx.state != StateCalling {
		return
	}
	tx.l.send(tx, tx.req)
	tx.intervalA *= 2
	tx.timerA = tx.l.clock.Schedule(tx.intervalA, TimerA, tx.onTimerA)
}

func (tx *InviteClientTx) onTimerB() {
	// RFC 6026 Section 8.1: Timer B only applies to the Calling state;
	// once a 1xx has arrived the transaction waits in Proceeding (a
	// proxy bounds that wait with Timer C instead).
	if tx.state != StateCalling {
		return
	}
	tx.timeout(TimerB)
}

func (tx *InviteClientTx) onTimerC() {
	if tx.state != StateCalling && tx.state != StateProceeding {
		return
	}
	tx.timeout(TimerC)
}

func (tx *InviteClientTx) onTimerD() { tx.terminate() }

func (tx *InviteClientTx) onTimerM() { tx.terminate() }

func (tx *InviteClientTx) timeout(id TimerID) {
	if tx.l.handler != nil {
		tx.l.handler.HandleTimeout(tx, id)
	}
	tx.terminate()
}

func (tx *InviteClientTx) terminate() {
	if tx.state == StateTerminated {
		return
	}
	tx.state = StateTerminated
	cancelTimers(tx.timerA, tx.timerB, tx.timerC, tx.timerD, tx.timerM)
	delete(tx.l.clientTxs, tx.key)
	if tx.l.handler != nil {
		tx.l.handler.HandleTerminated(tx)
	}
}
