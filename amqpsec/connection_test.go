package amqpsec

import (
	"bytes"
	"fmt"
	"sync"
	"testing"
)

func newTestConnection() *Connection {
	return NewConnection(Config{FrameMax: 4096, ChannelMax: 8})
}

func TestConnectionMultiFrameReassembly(t *testing.T) {
	c := newTestConnection()
	mustFeed(t, c, stream(openChannelFrame(1)))

	body := []byte("settlement-order-0001:USD/CNY")
	part1, part2, part3 := body[:10], body[10:20], body[20:]
	events := mustFeed(t, c, join(
		publishFrame(1),
		rawFrame(FrameHeader, 1, headerPayload(uint64(len(body)))),
		rawFrame(FrameBody, 1, part1),
		rawFrame(FrameBody, 1, part2),
		rawFrame(FrameBody, 1, part3),
	))

	msg := lastMessage(t, events)
	if msg.Channel != 1 {
		t.Fatalf("message channel = %d, want 1", msg.Channel)
	}
	if !bytes.Equal(msg.Body, body) {
		t.Fatalf("reassembled body = %q, want %q", msg.Body, body)
	}
	if got := msg.Method.Payload; !bytes.Equal(got, methodPayload(classBasic, methodBasicPublish)) {
		t.Fatalf("method payload = %x, want basic.publish", got)
	}
}

func TestConnectionZeroSizeBody(t *testing.T) {
	c := newTestConnection()
	mustFeed(t, c, stream(openChannelFrame(1)))
	events := mustFeed(t, c, join(
		publishFrame(1),
		rawFrame(FrameHeader, 1, headerPayload(0)),
	))
	msg := lastMessage(t, events)
	if len(msg.Body) != 0 {
		t.Fatalf("expected empty body, got %q", msg.Body)
	}

	_, err := c.Feed(rawFrame(FrameBody, 1, []byte("x")))
	requireViolation(t, err, KindSmuggling)
}

func TestConnectionMultiChannelInterleaved(t *testing.T) {
	c := newTestConnection()
	mustFeed(t, c, stream(openChannelFrame(1), openChannelFrame(2), openChannelFrame(3)))

	bodies := map[uint16][]byte{1: []byte("alpha"), 2: []byte("beta-beta"), 3: []byte("gamma")}
	var events []Event
	for _, ch := range []uint16{1, 2, 3} {
		events = append(events, mustFeed(t, c, join(
			publishFrame(ch),
			rawFrame(FrameHeader, ch, headerPayload(uint64(len(bodies[ch])))),
		))...)
	}
	events = append(events, mustFeed(t, c, rawFrame(FrameBody, 2, bodies[2][:4]))...)
	events = append(events, mustFeed(t, c, rawFrame(FrameBody, 1, bodies[1]))...)
	events = append(events, mustFeed(t, c, rawFrame(FrameBody, 3, bodies[3]))...)
	events = append(events, mustFeed(t, c, rawFrame(FrameBody, 2, bodies[2][4:]))...)

	got := map[uint16][]byte{}
	for _, ev := range events {
		if ev.Message != nil {
			got[ev.Message.Channel] = ev.Message.Body
		}
	}
	for ch, want := range bodies {
		if !bytes.Equal(got[ch], want) {
			t.Fatalf("channel %d body = %q, want %q", ch, got[ch], want)
		}
	}
}

func TestConnectionBodyOverflowSmuggling(t *testing.T) {
	c := newTestConnection()
	mustFeed(t, c, stream(
		openChannelFrame(1),
		publishFrame(1),
		rawFrame(FrameHeader, 1, headerPayload(4)),
	))
	_, err := c.Feed(rawFrame(FrameBody, 1, []byte("12345")))
	requireViolation(t, err, KindSmuggling)
}

func TestConnectionCumulativeBodyOverflowSmuggling(t *testing.T) {
	c := newTestConnection()
	mustFeed(t, c, stream(
		openChannelFrame(1),
		publishFrame(1),
		rawFrame(FrameHeader, 1, headerPayload(6)),
		rawFrame(FrameBody, 1, []byte("1234")),
	))
	_, err := c.Feed(rawFrame(FrameBody, 1, []byte("567")))
	requireViolation(t, err, KindSmuggling)
}

func TestConnectionMethodInjectedBeforeBodyComplete(t *testing.T) {
	c := newTestConnection()
	mustFeed(t, c, stream(
		openChannelFrame(1),
		publishFrame(1),
		rawFrame(FrameHeader, 1, headerPayload(10)),
		rawFrame(FrameBody, 1, []byte("1234")),
	))
	_, err := c.Feed(publishFrame(1))
	requireViolation(t, err, KindSmuggling)
}

func TestConnectionHeaderInjectedBeforeBodyComplete(t *testing.T) {
	c := newTestConnection()
	mustFeed(t, c, stream(
		openChannelFrame(1),
		publishFrame(1),
		rawFrame(FrameHeader, 1, headerPayload(10)),
		rawFrame(FrameBody, 1, []byte("1234")),
	))
	_, err := c.Feed(rawFrame(FrameHeader, 1, headerPayload(0)))
	requireViolation(t, err, KindSmuggling)
}

func TestConnectionUnexpectedBodyFrame(t *testing.T) {
	c := newTestConnection()
	mustFeed(t, c, stream(openChannelFrame(1)))
	_, err := c.Feed(rawFrame(FrameBody, 1, []byte("smuggled")))
	requireViolation(t, err, KindSmuggling)
}

func TestConnectionHeaderWithoutMethod(t *testing.T) {
	c := newTestConnection()
	mustFeed(t, c, stream(openChannelFrame(1)))
	_, err := c.Feed(rawFrame(FrameHeader, 1, headerPayload(0)))
	requireViolation(t, err, KindSmuggling)
}

func TestConnectionRejectsUnopenedChannel(t *testing.T) {
	frames := map[string][]byte{
		"method": publishFrame(3),
		"header": rawFrame(FrameHeader, 3, headerPayload(0)),
		"body":   rawFrame(FrameBody, 3, []byte("x")),
	}
	for name, frame := range frames {
		t.Run(name, func(t *testing.T) {
			c := newTestConnection()
			_, err := c.Feed(stream(frame))
			requireViolation(t, err, KindChannel)
		})
	}
}

func TestConnectionRejectsChannelBeyondMax(t *testing.T) {
	c := newTestConnection()
	_, err := c.Feed(stream(openChannelFrame(9)))
	requireViolation(t, err, KindChannel)

	c = NewConnection(Config{FrameMax: 4096, ChannelMax: 0})
	mustFeed(t, c, stream(openChannelFrame(65535)))
}

func TestConnectionRejectsClosedChannel(t *testing.T) {
	c := newTestConnection()
	mustFeed(t, c, stream(
		openChannelFrame(1),
		rawFrame(FrameMethod, 1, methodPayload(classChannel, methodChannelClose)),
		rawFrame(FrameMethod, 1, methodPayload(classChannel, methodChannelCloseOk)),
	))
	_, err := c.Feed(publishFrame(1))
	requireViolation(t, err, KindChannel)
}

func TestConnectionRejectsFramesWhileClosing(t *testing.T) {
	c := newTestConnection()
	mustFeed(t, c, stream(
		openChannelFrame(1),
		rawFrame(FrameMethod, 1, methodPayload(classChannel, methodChannelClose)),
	))
	_, err := c.Feed(publishFrame(1))
	requireViolation(t, err, KindChannel)
}

func TestConnectionChannelReopen(t *testing.T) {
	c := newTestConnection()
	mustFeed(t, c, stream(
		openChannelFrame(1),
		rawFrame(FrameMethod, 1, methodPayload(classChannel, methodChannelClose)),
		rawFrame(FrameMethod, 1, methodPayload(classChannel, methodChannelCloseOk)),
		openChannelFrame(1),
	))
	body := []byte("reopened")
	events := mustFeed(t, c, join(
		publishFrame(1),
		rawFrame(FrameHeader, 1, headerPayload(uint64(len(body)))),
		rawFrame(FrameBody, 1, body),
	))
	if msg := lastMessage(t, events); !bytes.Equal(msg.Body, body) {
		t.Fatalf("body = %q, want %q", msg.Body, body)
	}
}

func TestConnectionChannelZeroViolations(t *testing.T) {
	cases := map[string][]byte{
		"header":            rawFrame(FrameHeader, 0, headerPayload(0)),
		"body":              rawFrame(FrameBody, 0, []byte("x")),
		"content-method":    publishFrame(0),
		"heartbeat-payload": rawFrame(FrameHeartbeat, 0, []byte("x")),
	}
	for name, frame := range cases {
		t.Run(name, func(t *testing.T) {
			c := newTestConnection()
			_, err := c.Feed(stream(frame))
			if name == "heartbeat-payload" {
				requireViolation(t, err, KindProtocol)
			} else {
				requireViolation(t, err, KindChannel)
			}
		})
	}
}

func TestConnectionHeartbeatOnNonZeroChannel(t *testing.T) {
	c := newTestConnection()
	mustFeed(t, c, stream(openChannelFrame(1)))
	_, err := c.Feed(rawFrame(FrameHeartbeat, 1, nil))
	requireViolation(t, err, KindChannel)
}

func TestConnectionAllowsConnectionMethodsOnChannelZero(t *testing.T) {
	c := newTestConnection()
	events := mustFeed(t, c, stream(
		rawFrame(FrameMethod, 0, methodPayload(10, 10)),
		rawFrame(FrameHeartbeat, 0, nil),
		rawFrame(FrameMethod, 0, methodPayload(10, 30)),
	))
	if len(events) != 3 {
		t.Fatalf("expected 3 events, got %d", len(events))
	}
}

func TestConnectionLatchesViolation(t *testing.T) {
	c := newTestConnection()
	_, err1 := c.Feed(stream(publishFrame(7)))
	requireViolation(t, err1, KindChannel)

	_, err2 := c.Feed(stream(openChannelFrame(1)))
	if err2 != err1 {
		t.Fatalf("expected latched error %v, got %v", err1, err2)
	}
	if c.Err() != err1 {
		t.Fatalf("Err() = %v, want %v", c.Err(), err1)
	}
}

func TestConnectionConcurrentChannels(t *testing.T) {
	const channels = 16
	c := NewConnection(Config{FrameMax: 4096, ChannelMax: channels})
	mustFeed(t, c, ProtocolHeader)

	type result struct {
		channel uint16
		body    []byte
		err     error
	}
	results := make(chan result, channels)
	var wg sync.WaitGroup
	for ch := uint16(1); ch <= channels; ch++ {
		wg.Add(1)
		go func(ch uint16) {
			defer wg.Done()
			body := []byte(fmt.Sprintf("channel-%02d:%s", ch, bytes.Repeat([]byte{byte('a' + ch)}, 64)))
			data := join(
				openChannelFrame(ch),
				publishFrame(ch),
				rawFrame(FrameHeader, ch, headerPayload(uint64(len(body)))),
				rawFrame(FrameBody, ch, body[:17]),
				rawFrame(FrameBody, ch, body[17:50]),
				rawFrame(FrameBody, ch, body[50:]),
			)
			events, err := c.Feed(data)
			if err != nil {
				results <- result{channel: ch, err: err}
				return
			}
			for _, ev := range events {
				if ev.Message != nil {
					results <- result{channel: ch, body: ev.Message.Body}
					return
				}
			}
			results <- result{channel: ch, err: fmt.Errorf("no message completed")}
		}(ch)
	}
	wg.Add(1)
	go func() {
		defer wg.Done()
		for i := 0; i < 100; i++ {
			_ = c.Err()
		}
	}()
	wg.Wait()
	close(results)

	seen := map[uint16]bool{}
	for r := range results {
		if r.err != nil {
			t.Fatalf("channel %d: %v", r.channel, r.err)
		}
		want := []byte(fmt.Sprintf("channel-%02d:%s", r.channel, bytes.Repeat([]byte{byte('a' + r.channel)}, 64)))
		if !bytes.Equal(r.body, want) {
			t.Fatalf("channel %d body = %q, want %q", r.channel, r.body, want)
		}
		seen[r.channel] = true
	}
	for ch := uint16(1); ch <= channels; ch++ {
		if !seen[ch] {
			t.Fatalf("channel %d message missing", ch)
		}
	}
}

func TestConnectionConcurrentViolationIsolation(t *testing.T) {
	c := NewConnection(Config{FrameMax: 4096, ChannelMax: 4})
	mustFeed(t, c, append(append([]byte{}, ProtocolHeader...), openChannelFrame(1)...))

	var wg sync.WaitGroup
	errs := make(chan error, 2)
	wg.Add(2)
	go func() {
		defer wg.Done()
		_, err := c.Feed(rawFrame(FrameBody, 1, []byte("orphan")))
		errs <- err
	}()
	go func() {
		defer wg.Done()
		_, err := c.Feed(publishFrame(2))
		errs <- err
	}()
	wg.Wait()
	close(errs)
	for err := range errs {
		if err == nil {
			t.Fatal("expected violation")
		}
	}
	if c.Err() == nil {
		t.Fatal("connection should be blocked")
	}
}
