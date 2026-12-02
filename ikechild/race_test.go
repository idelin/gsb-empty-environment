package ikechild_test

import (
	"fmt"
	"math/rand"
	"runtime"
	"sync"
	"testing"

	"prescreen.local/ps-ffecf0f8fb/ikechild"
)

// TestRace_ESNWindowConcurrent hammers one ESN window from many goroutines;
// run under `go test -race`.
func TestRace_ESNWindowConcurrent(t *testing.T) {
	w := ikechild.NewESNWindow(128)
	var wg sync.WaitGroup
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			for i := 0; i < 3000; i++ {
				low := uint32(g*1_000_003 + i*7)
				_, _ = w.Check(low)
				if i%64 == 0 {
					_ = w.Stats()
				}
			}
		}(g)
	}
	wg.Wait()
	_ = w.Anchor()
}

// TestRace_CoordinatorDataPlaneConcurrent exercises the SPI lookup and the
// per-SA sequence counters from multiple goroutines at once.
func TestRace_CoordinatorDataPlaneConcurrent(t *testing.T) {
	c := ikechild.NewCoordinator(ikechild.Config{WindowSize: 64})
	if _, err := c.InstallChild(0x00000100, 0x00000200, nil, nil); err != nil {
		t.Fatal(err)
	}
	var wg sync.WaitGroup
	for g := 0; g < 6; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			counter := ikechild.NewSeqCounter(1<<32 - 1000 + uint64(g)*5000)
			for i := 0; i < 20_000; i++ {
				_, low := counter.Next()
				_, _ = c.InboundSequence(0x100, low)
				_, _, _ = c.NextOutbound(0x200)
				if i%128 == 0 {
					_ = c.ListSAs()
					_, _, _ = c.LookupSPI(0x100)
					_ = c.Events()
				}
				runtime.Gosched()
			}
		}(g)
	}
	wg.Wait()
}

// TestRace_ScenarioWithConcurrentReaders drives the deterministic interleaved
// chaos simulation on the main goroutine while reader goroutines snapshot the
// coordinator concurrently.
func TestRace_ScenarioWithConcurrentReaders(t *testing.T) {
	h := newSim(t, []ikechild.SPI{spiA_FOR_B}, []ikechild.SPI{spiB_FOR_A})

	var wg sync.WaitGroup
	stop := make(chan struct{})
	for g := 0; g < 4; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for {
				select {
				case <-stop:
					return
				default:
				}
				_ = h.coords["A"].ListSAs()
				_, _, _ = h.coords["A"].LookupSPI(spiA_NEW)
				_ = h.coords["A"].Events()
				_, _ = h.coords["B"].ActiveSA()
				runtime.Gosched()
			}
		}()
	}

	h.startRekeys(nonceASmall, nonceBSmall)
	h.chaosDrain(rand.New(rand.NewSource(7)), 4096)
	close(stop)
	wg.Wait()

	assertConverged(t, h, winnerA)
}

// TestRace_ParallelChaosScenarios runs independent full simulations in
// parallel subtests to catch any shared-state or locking defect.
func TestRace_ParallelChaosScenarios(t *testing.T) {
	for g := 0; g < 4; g++ {
		g := g
		t.Run(fmt.Sprintf("scenario-%d", g), func(t *testing.T) {
			t.Parallel()
			aNonce, bNonce := nonceASmall, nonceBSmall
			want := winnerA
			if g%2 == 1 {
				aNonce, bNonce = nonceBSmall, nonceASmall
				want = winnerB
			}
			h := newSim(t, []ikechild.SPI{spiA_FOR_B}, []ikechild.SPI{spiB_FOR_A})
			h.startRekeys(aNonce, bNonce)
			h.chaosDrain(rand.New(rand.NewSource(int64(100+g))), 4096)
			assertConverged(t, h, want)
			probeWinnerTraffic(t, h, want)
		})
	}
}
