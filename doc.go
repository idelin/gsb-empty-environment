// Package recover provides a zero-third-party-dependency streaming
// reassembly state machine for the paged binary record stream consumed by the
// reasoning-cache recovery service.
//
// # Physical layout
//
// The stream is a sequence of fixed 32 KiB physical pages (PageSize). Reads
// from the underlying network or storage may arrive in arbitrary chunks that
// are unrelated to page boundaries; Machine consumes bytes sequentially and
// tracks absolute offsets, so feeding one byte at a time, 64 KiB blocks or
// any other chunking yields identical records and damage counts.
//
// # Segment framing
//
// Every segment is prefixed by a 7-byte big-endian header:
//
//	[0:4]  masked checksum  uint32 = CRC-32/IEEE(header[4:7] || payload) XOR mask
//	[4:6]  payload length   uint16
//	[6]    segment type     SegmentSingle / SegmentFirst / SegmentMiddle / SegmentLast
//
// Segments are page-contained: a header plus its payload never crosses a
// page end. A logical record that is too large for one segment is split into
// First, zero or more Middle segments and a Last segment; a record that fits
// in one segment uses SegmentSingle. When fewer than 7 bytes remain in a
// page, the tail is zero padding and the next segment starts at the next
// page boundary.
//
// # Recovery
//
// Orphan Middle/Last segments, lengths that cross the page boundary,
// checksum failures, unknown headers, quota violations and sequence
// interruptions are reported through the Damage handler with the exact
// damaged byte range. The machine then discards the remainder of the current
// page and resumes parsing at the next 32 KiB page start, where subsequent
// valid records are recovered.
//
// # Resource bound
//
// A Machine assembles at most one record at a time into a buffer whose
// capacity is MaxRecordBytes (default 128 KiB, hard-clamped to
// DefaultMaxRecordBytes). Its other state is fixed-size; it does not buffer
// pages or the stream.
//
// # Usage
//
//	m := recover.New()
//	m.SetRecordHandler(func(r recover.Record) { process(r.Data) })
//	m.SetDamageHandler(func(d recover.Damage) {
//	    log.Printf("damage %s at [%d,%d)", d.Kind, d.Start, d.End)
//	})
//	_, _ = m.Write(block) // repeat for every read chunk
//	stats := m.Finish()
package recover
