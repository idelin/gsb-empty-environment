// Package pgstream provides an incremental, pure-standard-library parser for
// the PostgreSQL wire protocol version 3.
//
// It accepts arbitrary TCP fragment boundaries through Parser.Feed or
// Parser.Write and emits deterministic Event values. The first typeless
// StartupMessage, SSL/GSS negotiation request, or CancelRequest is parsed
// before the parser switches to the usual one-byte type plus four-byte
// big-endian length framing.
//
// Direction-specific overlapping message types are supported:
//
//   - 'D' is client Describe or server DataRow.
//   - 'E' is client Execute or server ErrorResponse.
//   - 'S' is client Sync or server ParameterStatus.
//   - 'H' is client Flush or server CopyOutResponse.
//
// Use WithDirection for a known client-to-server or server-to-client stream.
// DirectionAuto recognizes the initial packet and unambiguous message shapes.
//
// The parser keeps only pending framing state and a small reusable buffer.
// DataRow field bytes and Row.Columns storage are borrowed for the duration
// of the EventHandler callback. CloneEvent or Collector produces retained,
// independent events for tests and buffering layers.
//
// Typical streaming use:
//
//	handler := func(event pgstream.Event) error {
//	    switch event.Kind {
//	    case pgstream.EventRow:
//	        for _, column := range event.Row.Columns {
//	            if column.Null {
//	                // length == -1: SQL NULL
//	            } else if column.Length == 0 {
//	                // non-NULL empty value
//	            } else {
//	                _ = column.Value // valid during this callback
//	            }
//	        }
//	    }
//	    return nil
//	}
//	parser := pgstream.NewParser(handler, pgstream.WithDirection(pgstream.DirectionServer))
//	buffer := make([]byte, 64<<10)
//	for {
//	    n, err := conn.Read(buffer)
//	    if n > 0 {
//	        if err := parser.Feed(buffer[:n]); err != nil {
//	            var parseErr *pgstream.ParseError
//	            if errors.As(err, &parseErr) {
//	                log.Printf("%s at offset %d", parseErr.Code, parseErr.Offset)
//	            }
//	            return err
//	        }
//	    }
//	    if errors.Is(err, io.EOF) {
//	        return parser.Finish()
//	    }
//	    if err != nil {
//	        return err
//	    }
//	}
//
// For small complete fixtures, ParseAll returns all cloned events. For
// readers, ParseReader provides the same 64 KiB incremental loop.
package pgstream
