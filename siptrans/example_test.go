package siptrans_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-d830c2213f/siptrans"
)

type printTransport struct{}

func (printTransport) Send(m *siptrans.Message) error {
	if m.IsRequest {
		fmt.Printf(">> %s\n", m.Method)
	} else {
		fmt.Printf(">> %d %s\n", m.StatusCode, m.Reason)
	}
	return nil
}

type printTU struct{}

func (printTU) HandleRequest(tx siptrans.ServerTx, req *siptrans.Message) {}

func (printTU) HandleResponse(tx siptrans.ClientTx, resp *siptrans.Message) {
	fmt.Printf("TU got %d\n", resp.StatusCode)
}

func (printTU) HandleTimeout(tx siptrans.Tx, timer siptrans.TimerID) {
	fmt.Printf("TU timeout: timer %s\n", timer)
}

func (printTU) HandleTransportError(tx siptrans.Tx, err error) {}

func (printTU) HandleTerminated(tx siptrans.Tx) {}

// An INVITE client transaction over UDP retransmits on Timer A until a
// response arrives; a 486 completes the transaction and makes the
// transaction layer emit the ACK itself.
func Example() {
	clock := siptrans.NewClock()
	layer := siptrans.NewLayer(clock, printTransport{}, printTU{})
	invite := siptrans.NewRequest(siptrans.MethodInvite,
		"alice.example.com:5060", "UDP", "example", 1)
	tx, err := layer.NewInviteClientTx(invite)
	if err != nil {
		panic(err)
	}
	clock.Advance(500 * time.Millisecond) // Timer A fires
	_ = layer.Receive(siptrans.NewResponse(invite, 486, "Busy Here"))
	fmt.Println("state:", tx.State())

	// Output:
	// >> INVITE
	// >> INVITE
	// >> ACK
	// TU got 486
	// state: Completed
}
