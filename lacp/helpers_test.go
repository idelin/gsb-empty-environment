package lacp

import (
	"testing"
	"time"
)

const (
	actorSysPrio = 0x1000
	partnerPrio  = 0x2000
	groupKey     = uint16(0x0064)
)

func actorMAC() [6]byte { return [6]byte{0x02, 0x00, 0x00, 0x00, 0x00, 0x01} }
func peerMAC() [6]byte  { return [6]byte{0x02, 0x00, 0x00, 0x00, 0x00, 0x02} }

func newTestGroup(t *testing.T, maxActive int) *Group {
	t.Helper()
	g, err := NewGroup(GroupConfig{
		SystemPriority: actorSysPrio,
		System:         actorMAC(),
		AdminKey:       groupKey,
		MaxActiveLinks: maxActive,
		Active:         true,
	})
	if err != nil {
		t.Fatal(err)
	}
	return g
}

// peerPDU builds a LACPDU as if sent by the partner switch on a link. The
// Partner TLV mirrors the local Actor identity and reflects the local Sync bit.
func peerPDU(localPort, partnerPort uint16, localSync bool, shortTimeout bool) *LACPDU {
	actorState := StateActivity | StateAggregation | StateSync |
		StateCollecting | StateDistributing
	if shortTimeout {
		actorState |= StateTimeout
	}
	viewState := StateActivity | StateAggregation
	if localSync {
		viewState |= StateSync
	}
	return &LACPDU{
		Actor: InfoTLV{
			SystemPriority: partnerPrio,
			System:         peerMAC(),
			Key:            groupKey,
			PortPriority:   0x3000,
			PortNumber:     partnerPort,
			State:          actorState,
		},
		Partner: InfoTLV{
			SystemPriority: actorSysPrio,
			System:         actorMAC(),
			Key:            groupKey,
			PortPriority:   0x4000,
			PortNumber:     localPort,
			State:          viewState,
		},
		CollectorMaxDelay: 100,
	}
}

func deliver(t *testing.T, g *Group, localPort, partnerPort uint16, localSync, short bool) {
	t.Helper()
	frame, err := peerPDU(localPort, partnerPort, localSync, short).MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	if err := g.HandlePDU(localPort, frame); err != nil {
		t.Fatal(err)
	}
}

// converge exchanges LACPDUs and advances past Aggregate_Wait_Time so that
// every eligible port reaches its stable MUX state.
func converge(t *testing.T, g *Group, ports map[uint16]uint16) {
	t.Helper()
	for round := 0; round < 4; round++ {
		st := g.Status()
		for _, s := range st {
			if !s.PartnerValid {
				continue
			}
			deliver(t, g, s.PortNumber, ports[s.PortNumber], s.Sync, false)
		}
		g.TickVirtual(AggregateWaitTime + time.Millisecond)
	}
}

func statusByPort(g *Group) map[uint16]PortStatus {
	out := make(map[uint16]PortStatus)
	for _, s := range g.Status() {
		out[s.PortNumber] = s
	}
	return out
}

func addPorts(t *testing.T, g *Group, prio map[uint16]uint16) map[uint16]uint16 {
	t.Helper()
	partnerPorts := make(map[uint16]uint16)
	next := uint16(0x0100)
	for number, pri := range prio {
		if _, err := g.AddPort(PortConfig{Number: number, Priority: pri}); err != nil {
			t.Fatal(err)
		}
		partnerPorts[number] = next
		next++
	}
	return partnerPorts
}
