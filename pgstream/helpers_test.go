package pgstream_test

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"testing"

	"formal.local/w10b3-388952ed9e/pgstream"
)

func putU16(v uint16) []byte {
	b := make([]byte, 2)
	binary.BigEndian.PutUint16(b, v)
	return b
}

func putI16(v int16) []byte { return putU16(uint16(v)) }

func putU32(v uint32) []byte {
	b := make([]byte, 4)
	binary.BigEndian.PutUint32(b, v)
	return b
}

func putI32(v int32) []byte { return putU32(uint32(v)) }

func cstring(s string) []byte { return append([]byte(s), 0) }

func messageFrame(typ byte, payload []byte) []byte {
	var out bytes.Buffer
	out.WriteByte(typ)
	out.Write(putU32(uint32(len(payload) + 4)))
	out.Write(payload)
	return out.Bytes()
}

func concat(chunks ...[]byte) []byte {
	var out bytes.Buffer
	for _, chunk := range chunks {
		out.Write(chunk)
	}
	return out.Bytes()
}

func startupPacket(parameters [][2]string) []byte {
	var payload bytes.Buffer
	payload.Write(putU32(pgstream.ProtocolVersion30))
	for _, parameter := range parameters {
		payload.Write(cstring(parameter[0]))
		payload.Write(cstring(parameter[1]))
	}
	payload.WriteByte(0)
	return concat(putU32(uint32(payload.Len()+4)), payload.Bytes())
}

func cancelPacket(pid, secret uint32) []byte {
	return concat(putU32(16), putU32(pgstream.CancelRequestCode), putU32(pid), putU32(secret))
}

func sslPacket() []byte {
	return concat(putU32(8), putU32(pgstream.SSLRequestCode))
}

func parseWithChunks(t *testing.T, data []byte, chunkSize int, opts ...pgstream.Option) ([]pgstream.Event, error) {
	t.Helper()
	collector := &pgstream.Collector{}
	parser := pgstream.NewParser(collector.Handle, opts...)
	for start := 0; start < len(data); start += chunkSize {
		end := start + chunkSize
		if end > len(data) {
			end = len(data)
		}
		if err := parser.Feed(data[start:end]); err != nil {
			return collector.Events, err
		}
	}
	err := parser.Finish()
	return collector.Events, err
}

func parseWhole(t *testing.T, data []byte, opts ...pgstream.Option) []pgstream.Event {
	t.Helper()
	events, err := pgstream.ParseAll(data, opts...)
	if err != nil {
		t.Fatalf("ParseAll returned unexpected error: %v", err)
	}
	return events
}

func requireParseError(t *testing.T, err error, code pgstream.Code, offset int64) *pgstream.ParseError {
	t.Helper()
	if err == nil {
		t.Fatalf("expected error code %s at offset %d, got nil", code, offset)
	}
	parseErr, ok := pgstream.AsParseError(err)
	if !ok {
		t.Fatalf("expected *pgstream.ParseError, got %T: %v", err, err)
	}
	if parseErr.Code != code {
		t.Fatalf("error code = %q, want %q (error: %v)", parseErr.Code, code, parseErr)
	}
	if parseErr.Offset != offset {
		t.Fatalf("error offset = %d, want %d (error: %v)", parseErr.Offset, offset, parseErr)
	}
	return parseErr
}

func findMessages(events []pgstream.Event, typ byte) []*pgstream.Message {
	var found []*pgstream.Message
	for _, event := range events {
		if event.Kind == pgstream.EventMessage && event.Message != nil && event.Type == typ {
			found = append(found, event.Message)
		}
	}
	return found
}

func findRows(events []pgstream.Event) []pgstream.Row {
	var rows []pgstream.Row
	for _, event := range events {
		if event.Kind == pgstream.EventRow {
			rows = append(rows, event.Row)
		}
	}
	return rows
}

func sampleClientStream() []byte {
	startup := startupPacket([][2]string{
		{"user", "alice"},
		{"database", "ledger"},
		{"application_name", "shadow-proxy"},
	})
	query := messageFrame(pgstream.MsgQuery, cstring("SELECT 1"))
	parsePayload := concat(
		cstring("stmt_1"),
		cstring("SELECT $1::int4"),
		putU16(1), putU32(23),
	)
	parse := messageFrame(pgstream.MsgParse, parsePayload)
	bindPayload := concat(
		cstring("portal_1"),
		cstring("stmt_1"),
		putU16(1), putI16(1), // one binary parameter format
		putU16(2),
		putI32(-1),                                // NULL
		putI32(4), []byte{0x00, 0x01, 0x00, 0x02}, // binary integer containing zero bytes
		putU16(1), putI16(1), // one binary result format
	)
	bind := messageFrame(pgstream.MsgBind, bindPayload)
	describe := messageFrame(pgstream.MsgDescribe, concat([]byte{'P'}, cstring("portal_1")))
	execute := messageFrame(pgstream.MsgExecute, concat(cstring("portal_1"), putU32(100)))
	sync := messageFrame(pgstream.MsgSync, nil)
	copyQuery := messageFrame(pgstream.MsgQuery, cstring("COPY events FROM STDIN"))
	copyBlock1 := messageFrame(pgstream.MsgCopyData, []byte("1\x00alpha\n"))
	copyBlock2 := messageFrame(pgstream.MsgCopyData, []byte("2\tbeta\x00gamma\n"))
	copyDone := messageFrame(pgstream.MsgCopyDone, nil)
	terminate := messageFrame(pgstream.MsgTerminate, nil)
	return concat(startup, query, parse, bind, describe, execute, sync, copyQuery, copyBlock1, copyBlock2, copyDone, terminate)
}

func sampleServerRowStream() []byte {
	auth := messageFrame(pgstream.MsgAuthentication, putU32(0))
	parameterStatus := messageFrame(pgstream.MsgParameterStatus, concat(cstring("server_version"), cstring("17.0")))
	backendKey := messageFrame(pgstream.MsgBackendKeyData, concat(putU32(4242), putU32(99)))
	rowDescriptionPayload := concat(
		putU16(2),
		cstring("id"), putU32(0), putI16(0), putU32(23), putI16(4), putI32(-1), putI16(0),
		cstring("payload"), putU32(123), putI16(7), putU32(25), putI16(-1), putI32(-1), putI16(0),
	)
	rowDescription := messageFrame(pgstream.MsgRowDescription, rowDescriptionPayload)
	row1 := messageFrame(pgstream.MsgDataRow, concat(
		putU16(2),
		putI32(4), putU32(1),
		putI32(0), // empty non-NULL text
	))
	row2 := messageFrame(pgstream.MsgDataRow, concat(
		putU16(2),
		putI32(-1), // SQL NULL
		putI32(3), []byte{'a', 0x00, 'b'},
	))
	row3 := messageFrame(pgstream.MsgDataRow, concat(
		putU16(2),
		putI32(4), putU32(42),
		putI32(1), []byte{0x00}, // actual one-byte zero value
	))
	complete := messageFrame(pgstream.MsgCommandComplete, cstring("SELECT 3"))
	ready := messageFrame(pgstream.MsgReadyForQuery, []byte{'I'})
	return concat(auth, parameterStatus, backendKey, rowDescription, row1, row2, row3, complete, ready)
}

func sampleCopyOutStream() []byte {
	copyResponse := messageFrame(pgstream.MsgCopyOutResponse, concat(
		[]byte{0}, putU16(2), putI16(0), putI16(1),
	))
	block1 := messageFrame(pgstream.MsgCopyData, []byte("row-1\x00data\n"))
	block2 := messageFrame(pgstream.MsgCopyData, []byte("row-2\tbinary\x01\n"))
	done := messageFrame(pgstream.MsgCopyDone, nil)
	complete := messageFrame(pgstream.MsgCommandComplete, cstring("COPY 2"))
	ready := messageFrame(pgstream.MsgReadyForQuery, []byte{'I'})
	return concat(copyResponse, block1, block2, done, complete, ready)
}

func sampleCopyFailStream() []byte {
	response := messageFrame(pgstream.MsgCopyInResponse, concat([]byte{0}, putU16(1), putI16(0)))
	block := messageFrame(pgstream.MsgCopyData, []byte("partial\x00block"))
	fail := messageFrame(pgstream.MsgCopyFail, cstring("disk full"))
	errorFields := concat(
		[]byte{'S'}, cstring("ERROR"),
		[]byte{'C'}, cstring("53100"),
		[]byte{'M'}, cstring("could not write copy data"),
		[]byte{0},
	)
	errorResponse := messageFrame(pgstream.MsgErrorResponse, errorFields)
	ready := messageFrame(pgstream.MsgReadyForQuery, []byte{'E'})
	return concat(response, block, fail, errorResponse, ready)
}

func deterministicChunks(data []byte, seed int64) [][]byte {
	var chunks [][]byte
	pos := 0
	state := uint64(seed)
	for pos < len(data) {
		state = state*6364136223846793005 + 1442695040888963407
		size := 1 + int((state>>33)%23) // 1..23 bytes
		if pos+size > len(data) {
			size = len(data) - pos
		}
		chunks = append(chunks, data[pos:pos+size])
		pos += size
	}
	return chunks
}

func parseChunkList(t *testing.T, data []byte, chunks [][]byte, opts ...pgstream.Option) ([]pgstream.Event, error) {
	t.Helper()
	collector := &pgstream.Collector{}
	parser := pgstream.NewParser(collector.Handle, opts...)
	for _, chunk := range chunks {
		if err := parser.Feed(chunk); err != nil {
			return collector.Events, err
		}
	}
	return collector.Events, parser.Finish()
}

func eventSignature(events []pgstream.Event) string {
	var b bytes.Buffer
	for _, event := range events {
		fmt.Fprintf(&b, "kind=%d offset=%d type=%q dir=%d ", event.Kind, event.Offset, event.Type, event.Direction)
		if event.Initial != nil {
			fmt.Fprintf(&b, "initial=%d code=%#x len=%d params=%d pid=%d key=%d ",
				event.Initial.Kind, event.Initial.Code, event.Initial.Length, len(event.Initial.Parameters),
				event.Initial.PID, event.Initial.SecretKey)
			for _, kv := range event.Initial.Parameters {
				fmt.Fprintf(&b, "{%q=%q@%d/%d} ", kv.Key, kv.Value, kv.KeyOffset, kv.ValueOffset)
			}
		}
		if event.Message != nil {
			msg := event.Message
			fmt.Fprintf(&b, "msgLen=%d payOff=%d", msg.Length, msg.PayloadOffset)
			if msg.Query != nil {
				fmt.Fprintf(&b, " query=%q@%d", msg.Query.Query, msg.Query.QueryOffset)
			}
			if msg.Parse != nil {
				fmt.Fprintf(&b, " parse=%q/%q oids=%v", msg.Parse.Name, msg.Parse.Query, msg.Parse.ParameterOIDs)
			}
			if msg.Bind != nil {
				fmt.Fprintf(&b, " bind=%q/%q fmts=%v params=%d results=%v",
					msg.Bind.PortalName, msg.Bind.StatementName, msg.Bind.ParameterFormats,
					len(msg.Bind.Parameters), msg.Bind.ResultFormats)
				for _, param := range msg.Bind.Parameters {
					fmt.Fprintf(&b, " p%d(null=%v,len=%d,val=%x,off=%d,%d)", param.Index, param.Null, param.Length, param.Value, param.LengthOffset, param.ValueOffset)
				}
			}
			if msg.Describe != nil {
				fmt.Fprintf(&b, " describe=%q%q", msg.Describe.ObjectType, msg.Describe.Name)
			}
			if msg.Execute != nil {
				fmt.Fprintf(&b, " execute=%q rows=%d", msg.Execute.PortalName, msg.Execute.MaxRows)
			}
			if msg.RowDescription != nil {
				fmt.Fprintf(&b, " cols=%d", len(msg.RowDescription.Columns))
				for _, col := range msg.RowDescription.Columns {
					fmt.Fprintf(&b, " {%q oid=%d size=%d mod=%d fmt=%d@%d}", col.Name, col.DataTypeOID, col.TypeSize, col.TypeModifier, col.Format, col.NameOffset)
				}
			}
			if msg.CommandComplete != nil {
				fmt.Fprintf(&b, " tag=%q", msg.CommandComplete.CommandTag)
			}
			if msg.Ready != nil {
				fmt.Fprintf(&b, " ready=%q", msg.Ready.Status)
			}
			if msg.ErrorNotice != nil {
				for _, field := range msg.ErrorNotice.Fields {
					fmt.Fprintf(&b, " err{%q=%q@%d}", field.Type, field.Value, field.TypeOffset)
				}
			}
			if msg.CopyResponse != nil {
				fmt.Fprintf(&b, " copyResp fmt=%d n=%d formats=%v", msg.CopyResponse.Format, msg.CopyResponse.ColumnCount, msg.CopyResponse.ColumnFormats)
			}
			if msg.CopyData != nil {
				fmt.Fprintf(&b, " copyData=%x@%d", msg.CopyData.Data, msg.CopyData.DataOffset)
			}
			if msg.CopyFail != nil {
				fmt.Fprintf(&b, " copyFail=%q", msg.CopyFail.Message)
			}
			if msg.ParameterStatus != nil {
				fmt.Fprintf(&b, " param=%q=%q", msg.ParameterStatus.Name, msg.ParameterStatus.Value)
			}
			if msg.BackendKeyData != nil {
				fmt.Fprintf(&b, " key=%d/%d", msg.BackendKeyData.PID, msg.BackendKeyData.SecretKey)
			}
		}
		if event.Kind == pgstream.EventRow {
			fmt.Fprintf(&b, " rowCols=%d ", event.Row.ColumnCount)
			for _, col := range event.Row.Columns {
				fmt.Fprintf(&b, " c%d(null=%v,len=%d,val=%x,lo=%d,vo=%d) ", col.Index, col.Null, col.Length, col.Value, col.LengthOffset, col.ValueOffset)
			}
		}
		b.WriteString("|")
	}
	return b.String()
}
