package siptrans

import "time"

// NonInviteClientTx is the RFC 3261 Section 17.1.2 non-INVITE client
// transaction:
//
//	Trying --1xx--> Proceeding --final--> Completed (Timer K) --> Terminated
//
// Timer E retransmits the request on unreliable transports: doubling from
// T1 capped at T2 while Trying, and fixed at T2 while Proceeding.
// Timer F bounds Trying/Proceeding at 64*T1.
type NonInviteClientTx struct {
	baseTx

	timerE *Timer
	timerF *Timer
	timerK *Timer

	intervalE time.Duration
}

func newNonInviteClientTx(l *Layer, key Key, req *Message) *NonInviteClientTx {
	tx := &NonInviteClientTx{}
	tx.l = l
	tx.key = key
	tx.state = StateTrying
	tx.req = req
	tx.reliable = req.Via.Reliable()
	tx.intervalE = l.t1
	return tx
}

func (tx *NonInviteClientTx) start() {
	tx.l.send(tx, tx.req)
	if !tx.reliable {
		tx.timerE = tx.l.clock.Schedule(tx.intervalE, TimerE, tx.onTimerE)
	}
	tx.timerF = tx.l.clock.Schedule(64*tx.l.t1, TimerF, tx.onTimerF)
}

func (tx *NonInviteClientTx) receiveResponse(resp *Message) {
	switch tx.state {
	case StateTrying:
		switch {
		case resp.IsProvisional():
			tx.state = StateProceeding
			if !tx.reliable {
				// Slow down to the T2 retransmission interval.
				tx.timerE.Cancel()
				tx.intervalE = tx.l.t2
				tx.timerE = tx.l.clock.Schedule(tx.intervalE, TimerE, tx.onTimerE)
			}
			tx.passResponse(resp)
		case resp.IsFinal():
			tx.enterCompleted(resp)
		}
	case StateProceeding:
		if resp.IsProvisional() {
			tx.passResponse(resp)
		} else if resp.IsFinal() {
			tx.enterCompleted(resp)
		}
	case StateCompleted:
		// Absorb retransmissions of the final response.
	}
}

func (tx *NonInviteClientTx) enterCompleted(resp *Message) {
	cancelTimers(tx.timerE, tx.timerF)
	tx.state = StateCompleted
	tx.passResponse(resp)
	d := tx.l.t4
	if tx.reliable {
		d = 0
	}
	tx.timerK = tx.l.clock.Schedule(d, TimerK, tx.onTimerK)
}

func (tx *NonInviteClientTx) passResponse(resp *Message) {
	if tx.l.handler != nil {
		tx.l.handler.HandleResponse(tx, resp)
	}
}

func (tx *NonInviteClientTx) onTimerE() {
	switch tx.state {
	case StateTrying:
		tx.l.send(tx, tx.req)
		tx.intervalE = min(2*tx.intervalE, tx.l.t2)
		tx.timerE = tx.l.clock.Schedule(tx.intervalE, TimerE, tx.onTimerE)
	case StateProceeding:
		tx.l.send(tx, tx.req)
		tx.timerE = tx.l.clock.Schedule(tx.l.t2, TimerE, tx.onTimerE)
	}
}

func (tx *NonInviteClientTx) onTimerF() {
	if tx.state != StateTrying && tx.state != StateProceeding {
		return
	}
	if tx.l.handler != nil {
		tx.l.handler.HandleTimeout(tx, TimerF)
	}
	tx.terminate()
}

func (tx *NonInviteClientTx) onTimerK() { tx.terminate() }

func (tx *NonInviteClientTx) terminate() {
	if tx.state == StateTerminated {
		return
	}
	tx.state = StateTerminated
	cancelTimers(tx.timerE, tx.timerF, tx.timerK)
	delete(tx.l.clientTxs, tx.key)
	if tx.l.handler != nil {
		tx.l.handler.HandleTerminated(tx)
	}
}
