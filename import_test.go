package homa_test

import (
	"testing"
	"time"

	homa "prescreen.local/ps-0b04fd8109"
)

func TestPublicAPIFromExternalPackage(t *testing.T) {
	r := homa.NewReceiver(homa.ReceiverOptions{
		SegmentSize: 1024,
		WindowBytes: 16 * 1024,
		BusyTimeout: 100 * time.Millisecond,
	})
	s := homa.NewSender(homa.SenderOptions{SegmentSize: 1024, UnscheduledLimit: 2048})
	if err := s.AddMessageSize(1, 5000); err != nil {
		t.Fatal(err)
	}
	t0 := time.Unix(100, 0)
	var done *homa.Message
	for i := 0; i < 50 && done == nil; i++ {
		now := t0.Add(time.Duration(i) * time.Millisecond)
		for _, p := range s.NextPackets(now, 64) {
			out, err := r.HandlePacket(p, now)
			if err != nil {
				t.Fatal(err)
			}
			if out.Completed != nil {
				done = out.Completed
			}
			for _, q := range out.Outbound {
				if err := s.HandlePacket(q, now); err != nil {
					t.Fatal(err)
				}
			}
		}
		for _, p := range r.Poll(now) {
			if err := s.HandlePacket(p, now); err != nil {
				t.Fatal(err)
			}
		}
	}
	if done == nil || done.ID != 1 || done.Length != 5000 {
		t.Fatalf("message not completed: %+v", done)
	}
	if s.Pending() != 0 {
		t.Fatalf("pending messages = %d", s.Pending())
	}
	if r.WindowBytes() != 16*1024 {
		t.Fatalf("window = %d", r.WindowBytes())
	}
}
