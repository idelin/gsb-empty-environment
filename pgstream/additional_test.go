package pgstream_test

import (
	"fmt"
	"io"
	"sync"
	"testing"

	"formal.local/w10b3-388952ed9e/pgstream"
)

func TestAdditionalClientAndServerMessages(t *testing.T) {
	functionCall := messageFrame(pgstream.MsgFunctionCall, concat(
		putU32(1234),
		putU16(1), putI16(1), // one binary argument format
		putU16(2),
		putI32(-1), // NULL argument
		putI32(3), []byte("xyz"),
		putI16(1), // binary result
	))
	notification := messageFrame(pgstream.MsgNotification, concat(
		putU32(99), cstring("orders"), cstring("order-42"),
	))
	parameterDescription := messageFrame(pgstream.MsgParameterDescription, concat(
		putU16(2), putU32(23), putU32(25),
	))
	authSASL := messageFrame(pgstream.MsgAuthentication, concat(
		putU32(10), cstring("SCRAM-SHA-256"), cstring("SCRAM-SHA-256-PLUS"),
	))
	authOK := messageFrame(pgstream.MsgAuthentication, putU32(0))
	completionMessages := concat(
		messageFrame(pgstream.MsgParseComplete, nil),
		messageFrame(pgstream.MsgBindComplete, nil),
		messageFrame(pgstream.MsgCloseComplete, nil),
		messageFrame(pgstream.MsgEmptyQueryResponse, nil),
		messageFrame(pgstream.MsgNoData, nil),
		messageFrame(pgstream.MsgPortalSuspended, nil),
	)

	clientData := functionCall
	clientEvents := parseWhole(t, clientData, pgstream.WithDirection(pgstream.DirectionClient))
	calls := findMessages(clientEvents, pgstream.MsgFunctionCall)
	if len(calls) != 1 || calls[0].FunctionCall == nil {
		t.Fatalf("FunctionCall events = %+v", clientEvents)
	}
	call := calls[0].FunctionCall
	if call.FunctionID != 1234 || len(call.ArgumentFormats) != 1 || call.ArgumentFormats[0] != 1 ||
		len(call.Arguments) != 2 || !call.Arguments[0].Null ||
		call.Arguments[1].Null || string(call.Arguments[1].Value) != "xyz" || call.ResultFormat != 1 {
		t.Fatalf("FunctionCall mismatch: %+v", call)
	}

	serverData := concat(notification, parameterDescription, authSASL, authOK, completionMessages)
	serverEvents := parseWhole(t, serverData, pgstream.WithDirection(pgstream.DirectionServer))

	notifications := findMessages(serverEvents, pgstream.MsgNotification)
	if len(notifications) != 1 || notifications[0].Notification == nil {
		t.Fatalf("Notification missing: %+v", serverEvents)
	}
	notice := notifications[0].Notification
	if notice.PID != 99 || notice.Channel != "orders" || notice.Payload != "order-42" {
		t.Fatalf("Notification mismatch: %+v", notice)
	}

	parameterDescriptions := findMessages(serverEvents, pgstream.MsgParameterDescription)
	if len(parameterDescriptions) != 1 {
		t.Fatalf("ParameterDescription count = %d", len(parameterDescriptions))
	}
	oids := parameterDescriptions[0].ParameterDescription.ParameterOIDs
	if len(oids) != 2 || oids[0] != 23 || oids[1] != 25 {
		t.Fatalf("Parameter OIDs = %v", oids)
	}

	authMessages := findMessages(serverEvents, pgstream.MsgAuthentication)
	if len(authMessages) != 2 {
		t.Fatalf("Authentication messages = %d, want 2", len(authMessages))
	}
	sasl := authMessages[0].Authentication
	if sasl.AuthType != 10 || len(sasl.Mechanisms) != 2 ||
		sasl.Mechanisms[0] != "SCRAM-SHA-256" || sasl.Mechanisms[1] != "SCRAM-SHA-256-PLUS" {
		t.Fatalf("SASL authentication mismatch: %+v", sasl)
	}
	if authMessages[1].Authentication.AuthType != 0 {
		t.Fatalf("AuthenticationOk type = %d", authMessages[1].Authentication.AuthType)
	}

	for _, typ := range []byte{
		pgstream.MsgParseComplete, pgstream.MsgBindComplete, pgstream.MsgCloseComplete,
		pgstream.MsgEmptyQueryResponse, pgstream.MsgNoData, pgstream.MsgPortalSuspended,
	} {
		if found := findMessages(serverEvents, typ); len(found) != 1 {
			t.Fatalf("message %q count = %d", typ, len(found))
		}
	}

	assertSplitEquivalence(t, "additional-messages", serverData, pgstream.WithDirection(pgstream.DirectionServer))
}

func TestParserWriteAndReset(t *testing.T) {
	data := sampleServerRowStream()
	collector := &pgstream.Collector{}
	parser := pgstream.NewParser(collector.Handle, pgstream.WithDirection(pgstream.DirectionServer))
	var writer io.Writer = parser
	if _, err := writer.Write(data); err != nil {
		t.Fatalf("Write: %v", err)
	}
	if err := parser.Finish(); err != nil {
		t.Fatalf("Finish: %v", err)
	}
	if len(collector.Events) != len(parseWhole(t, data, pgstream.WithDirection(pgstream.DirectionServer))) {
		t.Fatalf("Write event count = %d", len(collector.Events))
	}

	parser.Reset()
	collector.Events = nil
	if _, err := parser.Write(sampleCopyOutStream()); err != nil {
		t.Fatalf("reset Write: %v", err)
	}
	if err := parser.Finish(); err != nil {
		t.Fatalf("reset Finish: %v", err)
	}
	if parser.CopyState() != pgstream.CopyIdle {
		t.Fatalf("copy state after reset+stream = %s", parser.CopyState())
	}
	if len(findMessages(collector.Events, pgstream.MsgCopyDone)) != 1 {
		t.Fatalf("reset parser did not parse second stream: %d events", len(collector.Events))
	}
}

func TestCloneEventIsIndependent(t *testing.T) {
	data := sampleServerRowStream()
	events := parseWhole(t, data, pgstream.WithDirection(pgstream.DirectionServer))
	var rowEvent pgstream.Event
	for _, event := range events {
		if event.Kind == pgstream.EventRow {
			rowEvent = event
			break
		}
	}
	if rowEvent.Kind != pgstream.EventRow || len(rowEvent.Row.Columns) != 2 {
		t.Fatalf("row event not found: %+v", rowEvent)
	}
	cloned := pgstream.CloneEvent(rowEvent)
	cloned.Row.Columns[0].Value[0] = 0xFF
	if rowEvent.Row.Columns[0].Value[0] == 0xFF {
		t.Fatal("CloneEvent did not independent copy row field bytes")
	}
}

func TestConcurrentParsers(t *testing.T) {
	data := sampleServerRowStream()
	const goroutines = 16
	var wg sync.WaitGroup
	errCh := make(chan error, goroutines)

	for worker := 0; worker < goroutines; worker++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			collector := &pgstream.Collector{}
			parser := pgstream.NewParser(collector.Handle, pgstream.WithDirection(pgstream.DirectionServer))
			for start := 0; start < len(data); start += 37 {
				end := start + 37
				if end > len(data) {
					end = len(data)
				}
				if err := parser.Feed(data[start:end]); err != nil {
					errCh <- err
					return
				}
			}
			if err := parser.Finish(); err != nil {
				errCh <- err
				return
			}
			if rows := findRows(collector.Events); len(rows) != 3 {
				errCh <- fmt.Errorf("row count = %d", len(rows))
			}
		}()
	}
	wg.Wait()
	close(errCh)
	for err := range errCh {
		if err != nil {
			t.Fatalf("concurrent parser: %v", err)
		}
	}
}
