// Package syslog provides a allocation-bounded, pure-standard-library streaming
// decoder for mixed RFC 6587 octet-counting and non-transparent RFC 5424 syslog
// streams.
//
// Use StreamDecoder.Push for network chunks from a TLS connection:
//
//	decoder := syslog.NewStreamDecoder()
//	events, err := decoder.Push(chunk)
//	if err != nil {
//	    var parseErr *syslog.ParseError
//	    if errors.As(err, &parseErr) {
//	        log.Printf("invalid syslog at offset %d: %v", parseErr.Offset, err)
//	    }
//	    return err
//	}
//	for _, event := range events {
//	    handle(event)
//	}
//
// Use NewDecoder when reading directly from an io.Reader. The same parser state
// machine backs both APIs, so arbitrary chunk boundaries produce identical
// events and absolute error offsets.
package syslog
