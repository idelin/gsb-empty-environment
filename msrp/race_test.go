package msrp_test

import (
	"bytes"
	"fmt"
	"sync"
	"testing"

	"formal.local/w03-d628e1f146/msrp"
)

// TestReassembler_ConcurrentDistinctKeys exercises the mutex and registry
// under -race: many connections/messages are processed in parallel.
func TestReassembler_ConcurrentDistinctKeys(t *testing.T) {
	registry := msrp.NewSessionRegistry()
	if err := registry.BindPair("conn-race", []string{fromSID}, []string{toSID}); err != nil {
		t.Fatal(err)
	}
	re := msrp.NewReassembler(msrp.Config{MaxMessageBytes: 1 << 20, MaxConcurrentMessages: 4096})
	re.SetRegistry(registry)

	const goroutines = 32
	const chunksPerMessage = 4
	var wg sync.WaitGroup
	errCh := make(chan error, goroutines)

	for g := 0; g < goroutines; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			mid := fmt.Sprintf("race-mid-%d", g)
			payload := bytes.Repeat([]byte{byte('A' + g%26)}, chunksPerMessage*4)
			for c := 0; c < chunksPerMessage; c++ {
				start := c*4 + 1
				end := start + 3
				flag := byte(msrp.FlagMore)
				if c == chunksPerMessage-1 {
					flag = msrp.FlagComplete
				}
				wire := chunkWire(
					fmt.Sprintf("race-tid-%d-%d", g, c), mid,
					fmt.Sprintf("%d-%d/%d", start, end, len(payload)),
					payload[c*4:end], flag)
				frame, err := decodeOne(t, wire)
				if err != nil {
					errCh <- err
					return
				}
				msg, err := re.Accept("conn-race", frame)
				if err != nil {
					errCh <- err
					return
				}
				if c == chunksPerMessage-1 {
					if msg == nil || !bytes.Equal(msg.Data, payload) {
						errCh <- fmt.Errorf("goroutine %d reassembly mismatch: msg=%v", g, msg)
						return
					}
				} else if msg != nil {
					errCh <- fmt.Errorf("goroutine %d completed early", g)
					return
				}
			}
		}(g)
	}
	wg.Wait()
	close(errCh)
	for err := range errCh {
		if err != nil {
			t.Fatal(err)
		}
	}
	if re.ActiveCount() != 0 {
		t.Fatalf("active count after concurrent run = %d", re.ActiveCount())
	}
}

// TestRegistry_ConcurrentVerify hammers the registry read path.
func TestRegistry_ConcurrentVerify(t *testing.T) {
	registry := msrp.NewSessionRegistry()
	if err := registry.BindPair("conn-r", []string{fromSID}, []string{toSID}); err != nil {
		t.Fatal(err)
	}
	var wg sync.WaitGroup
	for i := 0; i < 16; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for j := 0; j < 500; j++ {
				if err := registry.VerifyPaths("conn-r", toSID, fromSID); err != nil {
					t.Errorf("verify: %v", err)
					return
				}
			}
		}()
	}
	wg.Wait()
}
