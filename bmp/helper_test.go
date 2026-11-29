package bmp

import "net"

func testPeerHeader(peerType uint8, flags PeerFlags, asn uint32, addr string) PeerHeader {
	ip := net.ParseIP(addr)
	if flags&PeerFlags(FlagV) != 0 {
		ip = ip.To16()
	} else {
		ip = ip.To4()
	}
	return PeerHeader{
		PeerType: peerType,
		Flags:    flags,
		Address:  ip,
		AS:       asn,
		BGPID:    net.IPv4(192, 0, 2, 1).To4(),
	}
}

func locRIBHeader(flags PeerFlags) PeerHeader {
	return PeerHeader{
		PeerType: PeerTypeLocRIB,
		Flags:    flags,
		Address:  net.IPv4zero.To4(),
		BGPID:    net.IPv4zero.To4(),
	}
}

func testInitiation() *Message {
	return &Message{Initiation: &InitiationMessage{
		TLVs: []TLV{{Type: InitiationTLVSysName, Value: []byte("router-1")}},
	}}
}

func testPeerUp(ph PeerHeader) *Message {
	sent := BuildBGPOpen(65001, 90, 0x0A000001, nil)
	recv := BuildBGPOpen(65002, 90, 0x0A000002, nil)
	localAddr := net.IPv4(10, 0, 0, 1).To4()
	if ph.Flags&PeerFlags(FlagV) != 0 {
		localAddr = net.ParseIP("2001:db8::1").To16()
	}
	return &Message{PeerUp: &PeerUpNotification{
		Peer:       ph,
		LocalAddr:  localAddr,
		LocalPort:  179,
		RemotePort: 51234,
		SentOpen:   sent,
		RecvOpen:   recv,
	}}
}

func monitorWithInitiation() *Monitor {
	m := NewMonitor()
	if err := m.HandleMessage(testInitiation()); err != nil {
		panic(err)
	}
	return m
}

func routeMessage(ph PeerHeader, bgp *BGPMessage) *Message {
	return &Message{RouteMonitor: &RouteMonitoringMessage{Peer: ph, BGP: bgp}}
}

func v4Prefix(s string, bits uint8) Prefix {
	return Prefix{AFI: AFIIPv4, IP: net.ParseIP(s).To4(), PrefixLen: bits}
}

func v6Prefix(s string, bits uint8) Prefix {
	return Prefix{AFI: AFIIPv6, IP: net.ParseIP(s).To16(), PrefixLen: bits}
}
