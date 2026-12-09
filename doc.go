// Package sparql provides an incremental, event-driven parser for large
// W3C SPARQL 1.1 query and update scripts.
//
// The parser is designed for a Go request gateway that receives byte chunks
// from a network reader. Create a Parser with a Handler, call Write for every
// arbitrary chunk, and call Close at end of input:
//
//	handler := sparql.HandlerFunc(func(e sparql.Event) error {
//	    switch e.Type {
//	    case sparql.EventPrefixDecl:
//	        fmt.Printf("PREFIX %s = %s\n", e.Prefix, e.IRI)
//	    case sparql.EventLiteral:
//	        fmt.Printf("literal %q\n", e.Value)
//	    }
//	    return nil
//	})
//	parser := sparql.NewParser(handler)
//	for {
//	    n, err := reader.Read(buf)
//	    if n > 0 {
//	        if _, writeErr := parser.Write(buf[:n]); writeErr != nil {
//	            return writeErr
//	        }
//	    }
//	    if err == io.EOF {
//	        break
//	    }
//	}
//	return parser.Close()
//
// ParseReader and ParseBytes are convenience wrappers. The parser never
// buffers the complete script or builds a syntax tree. It retains only the
// current lexical token, small cross-chunk escape/delimiter state, prefix
// bindings, and the delimiter/structural stack.
//
// All Position values use original byte offsets and one-based line/byte
// columns. Because coordinate tracking and lexical state are independent of
// Write boundaries, feeding one complete slice or any sequence of splits
// produces the same events, expanded IRIs, normalized literals, and
// coordinates. Malformed input returns a *ParseError at the first implicated
// byte with a stable ErrorKind; parsing stops safely without panicking.
package sparql
