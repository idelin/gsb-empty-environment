package dplpmtud_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-2bc4ac5636/dplpmtud"
)

// udpProbeSender is the transport integration point: it would build a
// packetization layer probe of the requested size and transmit it.
type udpProbeSender struct{ last int }

func (s *udpProbeSender) SendProbe(size int) { s.last = size }

func Example() {
	sender := &udpProbeSender{}
	machine, err := dplpmtud.NewMachine(sender, dplpmtud.Config{
		MinPMTU:         1200, // MIN_PLPMTU
		BasePMTU:        1200, // BASE_PLPMTU
		MaxPMTU:         1500, // MAX_PLPMTU
		HeaderOverhead:  48,   // QUIC + UDP + IP headers, for example
		MinMPS:          1152, // guaranteed payload floor
		MaxProbes:       3,    // MAX_PROBES
		ProbeTimeout:    10 * time.Second,
		RaiseTimer:      10 * time.Minute,
		ErrorRetryTimer: 30 * time.Second,
		Mode:            dplpmtud.SearchBinary,
	})
	if err != nil {
		panic(err)
	}

	if err := machine.Enable(); err != nil { // DISABLED -> BASE
		panic(err)
	}

	// The transport confirms each probe via ProbeAcked; here the base probe
	// succeeds and the binary search starts.
	machine.ProbeAcked(sender.last) // BASE -> SEARCH

	// Non-probe data loss triggers an in-band black hole probe, never an
	// immediate PLPMTU shrink.
	machine.DataLost()

	// ICMP PTB messages are range-validated before being trusted.
	if err := machine.HandlePTB(1400); err != nil {
		// Forged/stale PTB rejected: state is unchanged.
		fmt.Println("ptb rejected")
	}

	// Size all normal datagrams from the effective PLPMTU / MPS, which never
	// drops below MinMPS.
	_ = machine.CurrentPLPMTU()
	_ = machine.CurrentMPS()

	// Drive timers from the transport event loop.
	machine.Poll()

	fmt.Println(machine.State())
	// Output:
	// ptb rejected
	// SEARCH
}
