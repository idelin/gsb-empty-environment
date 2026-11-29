package siptrans

import "time"

// recordTransport captures every message the layer sends.
type recordTransport struct {
	sent []*Message
}

func (r *recordTransport) Send(m *Message) error {
	r.sent = append(r.sent, m)
	return nil
}

func (r *recordTransport) count() int { return len(r.sent) }

func (r *recordTransport) last() *Message {
	if len(r.sent) == 0 {
		return nil
	}
	return r.sent[len(r.sent)-1]
}

func (r *recordTransport) countRequests(method string) int {
	n := 0
	for _, m := range r.sent {
		if m.IsRequest && m.Method == method {
			n++
		}
	}
	return n
}

func (r *recordTransport) countResponses(code int) int {
	n := 0
	for _, m := range r.sent {
		if !m.IsRequest && m.StatusCode == code {
			n++
		}
	}
	return n
}

type reqEvent struct {
	tx  ServerTx
	req *Message
}

type respEvent struct {
	tx   ClientTx
	resp *Message
}

// recordTU implements Handler and records every callback.
type recordTU struct {
	requests    []reqEvent
	responses   []respEvent
	timeouts    []TimerID
	terminated  []Tx
	transportEr int
}

func (r *recordTU) HandleRequest(tx ServerTx, req *Message) {
	r.requests = append(r.requests, reqEvent{tx, req})
}

func (r *recordTU) HandleResponse(tx ClientTx, resp *Message) {
	r.responses = append(r.responses, respEvent{tx, resp})
}

func (r *recordTU) HandleTimeout(tx Tx, timer TimerID) {
	r.timeouts = append(r.timeouts, timer)
}

func (r *recordTU) HandleTransportError(tx Tx, err error) { r.transportEr++ }

func (r *recordTU) HandleTerminated(tx Tx) { r.terminated = append(r.terminated, tx) }

func newTestLayer(opts ...Option) (*Clock, *recordTransport, *recordTU, *Layer) {
	clock := NewClock()
	tr := &recordTransport{}
	tu := &recordTU{}
	l := NewLayer(clock, tr, tu, opts...)
	return clock, tr, tu, l
}

func inviteReq(branch string) *Message {
	return NewRequest(MethodInvite, "alice.example.com:5060", "UDP", branch, 1)
}

func ackTo(invite *Message) *Message {
	return BuildAck(invite)
}

const (
	t1 = 500 * time.Millisecond
	t2 = 4 * time.Second
	t4 = 5 * time.Second
)
