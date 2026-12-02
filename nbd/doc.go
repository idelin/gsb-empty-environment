// Package nbd is a standard-library-only NBD (Network Block Device) client
// implementing fixed-newstyle negotiation and a multiplexed transmission
// phase that safely reassembles out-of-order structured reply fragments.
//
// # Negotiation
//
// Dial performs the complete handshake in one call:
//
//	conn, info, meta, err := nbd.Dial(ctx, rawConn, nbd.DialConfig{
//	    Export:            "disk",
//	    StructuredReplies: true,
//	    MetaQueries:       []string{"base:allocation"},
//	})
//
// The lower-level Handshaker type exposes Greet, Go, EnableStructuredReply
// and SetMetaContext individually for custom negotiation flows.
//
// Multiplexed I/O
//
// Conn allows many goroutines to issue commands concurrently. A single
// internal reader goroutine demultiplexes simple and structured replies by
// their 64-bit cookie. Structured NBD_CMD_READ fragments (OFFSET_DATA,
// OFFSET_HOLE and the terminal NONE/ERROR/ERROR_OFFSET chunks) may arrive
// interleaved with other requests and in arbitrary offset order; the
// assembler rejects overlapping bytes, out-of-range fragments, uncovered
// ERROR_OFFSET boundaries and any gap when NBD_REPLY_FLAG_DONE arrives, so a
// malformed server can never silently corrupt or misplace data.
//
//	err := conn.ReadAt(ctx, buf, offset)
//	err = conn.WriteZeroes(ctx, offset, length, noHole, fua)
//	status, err := conn.BlockStatus(ctx, offset, length)
//
// BLOCK_STATUS extent lists are validated per metadata context: they must
// start at the request offset, contain no zero-length extents, total exactly
// the requested length (an over-long final extent is truncated), and adjacent
// same-flag extents are merged.
package nbd
