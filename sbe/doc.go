// Package sbe implements a schema-driven, incremental decoder for FIX Simple
// Binary Encoding (SBE) 2.0 message streams using only the Go standard library.
//
// The package accepts both pull-based readers and arbitrarily segmented push
// input through StreamParser. A compiled Schema describes frame templates,
// packed root fields, recursive repeating groups, bitsets, composites, null
// sentinels, and length-prefixed variable data. The same offset-aware cursor is
// used for every input segmentation, so chunk boundaries do not change event
// order, decoded values, or absolute byte offsets.
//
// Typical pull usage:
//
//	schema, err := sbe.ParseSchemaXML(xmlBytes)
//	if err != nil {
//	    log.Fatal(err)
//	}
//	handler := &myHandler{} // embed sbe.BaseHandler and override callbacks
//	if err := sbe.Decode(conn, schema, handler, sbe.WithPaths(false)); err != nil {
//	    var parseErr *sbe.ParseError
//	    if errors.As(err, &parseErr) {
//	        log.Printf("%s at offset %d: %s", parseErr.Category, parseErr.Offset, parseErr.Message)
//	    }
//	    log.Fatal(err)
//	}
//
// Push usage:
//
//	parser, err := sbe.NewStream(schema, handler)
//	if err != nil {
//	    log.Fatal(err)
//	}
//	for {
//	    n, err := conn.Read(chunk)
//	    if n > 0 {
//	        if _, feedErr := parser.Feed(chunk[:n]); feedErr != nil {
//	            log.Fatal(feedErr)
//	        }
//	    }
//	    if err == io.EOF {
//	        break
//	    }
//	    if err != nil {
//	        log.Fatal(err)
//	    }
//	}
//	if err := parser.Close(); err != nil {
//	    log.Fatal(err)
//	}
//
// Handler payload pointers are borrowed from the decoder and remain valid only
// during the callback. Use FieldEvent.Clone or VarEvent.Clone when an event
// must be retained.
package sbe
