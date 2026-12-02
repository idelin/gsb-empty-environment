// Package pcp implements RFC 6887 Port Control Protocol (PCP) message
// codec, options, and an ownership-checked mapping table for a CGNAT
// control plane.
//
// The package depends only on the Go standard library. The Server type
// processes decoded requests in memory and can be adapted to a UDP
// listener by calling HandlePacket.
package pcp
