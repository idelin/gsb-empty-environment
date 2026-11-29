package siptrans

import "fmt"

// NonInviteServerTx is the RFC 3261 Section 17.2.2 non-INVITE server
// transaction:
//
//	Trying --1xx from TU--> Proceeding --final from TU--> Completed (Timer J)
//
// Retransmitted requests are absorbed while Trying and trigger a
// retransmission of the most recent response while Proceeding or
// Completed. Timer J (64*T1 unreliable, 0 reliable) bounds Completed.
type NonInviteServerTx struct {
	baseTx

	timerJ   *Timer
	lastResp *Message
}

func newNonInviteServerTx(l *Layer, key Key, req *Message) *NonInviteServerTx {
	tx := &NonInviteServerTx{}
	tx.l = l
	tx.key = key
	tx.state = StateTrying
	tx.req = req
	tx.reliable = req.Via.Reliable()
	return tx
}

func (tx *NonInviteServerTx) start() {
	if tx.l.handler != nil {
		tx.l.handler.HandleRequest(tx, tx.req)
	}
}

// receiveRequest handles a retransmitted request.
func (tx *NonInviteServerTx) receiveRequest(req *Message) {
	switch tx.state {
	case StateTrying:
		// Absorb: no response has been generated yet.
	case StateProceeding, StateCompleted:
		if tx.lastResp != nil {
			tx.l.send(tx, tx.lastResp)
		}
	}
}

// Respond hands a TU-generated response to the transaction.
func (tx *NonInviteServerTx) Respond(resp *Message) error {
	if resp.IsRequest {
		return fmt.Errorf("siptrans: Respond requires a response message")
	}
	switch tx.state {
	case StateTrying, StateProceeding:
	default:
		return fmt.Errorf("siptrans: cannot respond in state %s", tx.state)
	}
	switch {
	case resp.IsProvisional():
		tx.state = StateProceeding
		tx.lastResp = resp
		tx.l.send(tx, resp)
	case resp.IsFinal():
		tx.state = StateCompleted
		tx.lastResp = resp
		tx.l.send(tx, resp)
		d := 64 * tx.l.t1
		if tx.reliable {
			d = 0
		}
		tx.timerJ = tx.l.clock.Schedule(d, TimerJ, tx.onTimerJ)
	default:
		return fmt.Errorf("siptrans: invalid status code %d", resp.StatusCode)
	}
	return nil
}

func (tx *NonInviteServerTx) onTimerJ() { tx.terminate() }

func (tx *NonInviteServerTx) terminate() {
	if tx.state == StateTerminated {
		return
	}
	tx.state = StateTerminated
	tx.timerJ.Cancel()
	delete(tx.l.serverTxs, tx.key)
	if tx.l.handler != nil {
		tx.l.handler.HandleTerminated(tx)
	}
}
