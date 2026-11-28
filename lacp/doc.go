// Package lacp is a zero-dependency IEEE 802.1AX (LACP) implementation for a
// network device control plane. It contains:
//
//   - A strict binary codec for the fixed 110-octet LACPDU (Slow Protocols
//     Subtype 0x01), including the Actor, Partner and Collector TLVs and the
//     eight one-bit State flags.
//   - The per-port Receive (RX) machine: INITIALIZE, PORT_DISABLED, EXPIRED,
//     LACP_DISABLED, DEFAULTED and CURRENT, with the 3 s short / 90 s long
//     current_while distinction and the 3 s EXPIRED grace period.
//   - The Periodic Transmission machine: fast 1 s / slow 30 s cadence,
//     immediate Need-To-Transmit (NTT) sends on state changes and a rolling
//     one-second window that limits each port to three LACPDUs.
//   - The Selection Logic: SELECTED / STANDBY / UNSELECTED arbitration under
//     MaxActiveLinks, deterministic (PortPriority, PortNumber) ordering,
//     sub-millisecond standby promotion on active-link failure and a hard ban
//     on aggregating an individual link (partner Aggregation=0).
//   - The coupled control Multiplexer (MUX): DETACHED, WAITING, ATTACHED and
//     COLLECTING_DISTRIBUTING, including Aggregate_Wait_Time debouncing and
//     the unidirectional black-hole guard that stops Distributing as soon as
//     the peer's Partner TLV reports us unsynchronized.
//
// Time is driven explicitly. Call Group.Tick from a real timer, or
// Group.TickVirtual with a chosen duration for deterministic testing; incoming
// frames are delivered with Group.HandlePDU.
//
//	g, _ := lacp.NewGroup(lacp.GroupConfig{
//	    SystemPriority: 0x1000,
//	    System:         [6]byte{2, 0, 0, 0, 0, 1},
//	    AdminKey:       100,
//	    MaxActiveLinks: 2,
//	    Active:         true,
//	    OnTransmit:     func(portID uint16, frame []byte) { /* send frame */ },
//	})
//	g.AddPort(lacp.PortConfig{Number: 1, Priority: 10})
//	// ... feed received LACPDUs and call g.Tick() periodically.
package lacp
