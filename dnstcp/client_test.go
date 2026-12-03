package dnstcp

import (
	"context"
	"sync"
	"testing"
	"time"
)

func TestHalfAndStickyPacketReassembly(t *testing.T) {
	srv := startTestServerAsync(t)
	defer srv.close()

	client := srv.client(t, Config{QueryTimeout: 3 * time.Second})
	defer client.Close()

	// Every response byte goes out in its own TCP segment, and several
	// responses are coalesced back-to-back on the server side.
	srv.enableByteAtATimeWrites(time.Millisecond)

	const n = 6
	queries := make([][]byte, n)
	for i := range queries {
		queries[i] = buildQuery(uint16(100+i), "frag.test.", 1)
	}

	go func() {
		replies := make(map[uint16][]byte)
		for i := 0; i < n; i++ {
			q, err := srv.readQuery()
			if err != nil {
				return
			}
			key, _ := QuestionKey(q)
			reply := setMarker(buildReply(key.id, "frag.test.", 1, 0), byte(key.id-100))
			replies[key.id] = reply
		}
		// One underlying write containing every frame = sticky packets.
		var buf [0xFFFF]byte
		var raw = buf[:0]
		for _, r := range replies {
			raw = appendU16(raw, uint16(len(r)))
			raw = append(raw, r...)
		}
		_, _ = srv.rawConn().Write(raw)
	}()

	got := make([][]byte, n)
	var wg sync.WaitGroup
	errs := make(chan error, n)
	for i, q := range queries {
		wg.Add(1)
		go func(i int, q []byte) {
			defer wg.Done()
			reply, err := client.Exchange(context.Background(), q)
			if err != nil {
				errs <- err
				return
			}
			got[i] = reply
		}(i, q)
	}
	wg.Wait()
	close(errs)
	for err := range errs {
		t.Fatalf("Exchange: %v", err)
	}
	for i, reply := range got {
		id, _ := QueryID(reply)
		if int(id) != 100+i {
			t.Fatalf("reply %d delivered wrong ID: got %d", i, id)
		}
		if markerOf(reply) != byte(i) {
			t.Fatalf("reply %d carries another caller's payload (marker=%d)", i, markerOf(reply))
		}
	}
	if stats := client.Stats(); stats.TotalReplies != n {
		t.Fatalf("reply count: %+v", stats)
	}
}

func TestOutOfOrderResponsesDeliveredPrecisely(t *testing.T) {
	srv := startTestServerAsync(t)
	defer srv.close()

	client := srv.client(t, Config{QueryTimeout: 3 * time.Second})
	defer client.Close()

	const n = 8
	queries := make([][]byte, n)
	for i := range queries {
		queries[i] = buildQuery(uint16(200+i), "order.test.", 1)
	}

	go func() {
		keys := make(map[uint16]slotKey)
		for i := 0; i < n; i++ {
			q, err := srv.readQuery()
			if err != nil {
				return
			}
			k, _ := QuestionKey(q)
			keys[k.id] = k
		}
		// Reverse reply order, unique rcode per original request.
		for i := n - 1; i >= 0; i-- {
			id := uint16(200 + i)
			_ = keys[id]
			reply := setMarker(buildReply(id, "order.test.", 1, 0), byte(i))
			_ = srv.write(reply)
			time.Sleep(2 * time.Millisecond)
		}
	}()

	replies := make([][]byte, n)
	var wg sync.WaitGroup
	errs := make(chan error, n)
	for i, q := range queries {
		wg.Add(1)
		go func(i int, q []byte) {
			defer wg.Done()
			r, err := client.Exchange(context.Background(), q)
			if err != nil {
				errs <- err
				return
			}
			replies[i] = r
		}(i, q)
	}
	wg.Wait()
	close(errs)
	for err := range errs {
		t.Fatalf("Exchange: %v", err)
	}
	for i, r := range replies {
		id, _ := QueryID(r)
		if int(id) != 200+i {
			t.Fatalf("caller %d got ID %d", i, id)
		}
		if markerOf(r) != byte(i) {
			t.Fatalf("caller %d got another caller's payload (marker=%d)", i, markerOf(r))
		}
	}
}
