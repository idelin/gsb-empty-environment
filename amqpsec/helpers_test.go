package amqpsec

import (
	"encoding/binary"
	"testing"
)

func methodPayload(classID, methodID uint16, args ...byte) []byte {
	p := make([]byte, 4, 4+len(args))
	binary.BigEndian.PutUint16(p[0:2], classID)
	binary.BigEndian.PutUint16(p[2:4], methodID)
	return append(p, args...)
}

func headerPayload(bodySize uint64) []byte {
	p := make([]byte, 14)
	binary.BigEndian.PutUint16(p[0:2], classBasic)
	binary.BigEndian.PutUint64(p[4:12], bodySize)
	binary.BigEndian.PutUint16(p[12:14], 0x8000)
	return p
}

func rawFrame(frameType byte, channel uint16, payload []byte) []byte {
	b := make([]byte, frameOverhead+len(payload))
	b[0] = frameType
	binary.BigEndian.PutUint16(b[1:3], channel)
	binary.BigEndian.PutUint32(b[3:7], uint32(len(payload)))
	copy(b[7:], payload)
	b[len(b)-1] = FrameEnd
	return b
}

func stream(parts ...[]byte) []byte {
	var out []byte
	out = append(out, ProtocolHeader...)
	for _, p := range parts {
		out = append(out, p...)
	}
	return out
}

func join(parts ...[]byte) []byte {
	var out []byte
	for _, p := range parts {
		out = append(out, p...)
	}
	return out
}

func openChannelFrame(channel uint16) []byte {
	return rawFrame(FrameMethod, channel, methodPayload(classChannel, methodChannelOpen))
}

func publishFrame(channel uint16) []byte {
	return rawFrame(FrameMethod, channel, methodPayload(classBasic, methodBasicPublish))
}

func mustFeed(t *testing.T, c *Connection, data []byte) []Event {
	t.Helper()
	events, err := c.Feed(data)
	if err != nil {
		t.Fatalf("Feed failed: %v", err)
	}
	return events
}

func requireViolation(t *testing.T, err error, kind ViolationKind) *ViolationError {
	t.Helper()
	if err == nil {
		t.Fatalf("expected %v violation, got nil error", kind)
	}
	ve, ok := err.(*ViolationError)
	if !ok {
		t.Fatalf("expected *ViolationError, got %T: %v", err, err)
	}
	if ve.Kind != kind {
		t.Fatalf("expected %v violation, got %v: %v", kind, ve.Kind, ve)
	}
	return ve
}

func lastMessage(t *testing.T, events []Event) *Message {
	t.Helper()
	for i := len(events) - 1; i >= 0; i-- {
		if events[i].Message != nil {
			return events[i].Message
		}
	}
	t.Fatal("no completed message in events")
	return nil
}
