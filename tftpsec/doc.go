// Package tftpsec provides a strict, attack-resistant TFTP protocol codec and
// a TID-bound session state machine for security-focused firmware distribution
// servers.
//
// It implements the wire formats of RFC 1350 (RRQ/WRQ/DATA/ACK/ERROR) and the
// option extensions of RFC 2347 (OACK), RFC 2348 (blksize), RFC 2349
// (tsize/timeout) and RFC 7440 (windowsize), using only the Go standard
// library.
//
// The package is transport agnostic: Engine.Handle consumes one datagram plus
// its sender Peer and returns encoded reply datagrams. A thin UDP loop
// (ServePacketConn) is provided for direct use. All validation failures are
// surfaced as typed errors carrying the TFTP ERROR code that should be sent
// back to the peer.
//
// Typical server usage:
//
//	fsys, _ := tftpsec.NewRootFS("/srv/tftp")
//	engine, _ := tftpsec.NewEngine(tftpsec.Config{
//	    Policy: tftpsec.DefaultPolicy(),
//	    FS:     fsys,
//	})
//	conn, _ := net.ListenUDP("udp", &net.UDPAddr{Port: 69})
//	_ = tftpsec.ServePacketConn(ctx, conn, engine)
//
// For an existing socket or custom transport, call Engine.Handle with the
// sender Peer and write the returned datagrams back to that peer.
package tftpsec
