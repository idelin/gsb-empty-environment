package ikechild_test

import (
	"math/rand"
	"testing"

	"prescreen.local/ps-ffecf0f8fb/ikechild"
)

// TestSim_ChaosHighVolume runs hundreds of independently seeded deterministic
// delivery schedules per nonce ordering. It is the broad interleaving
// backstop for the hand-written script and the 48 seeded subtests.
func TestSim_ChaosHighVolume(t *testing.T) {
	orders := []struct {
		name string
		a    []byte
		b    []byte
		want winnerExpectation
	}{
		{"A-wins", nonceASmall, nonceBSmall, winnerA},
		{"B-wins", nonceBSmall, nonceASmall, winnerB},
	}
	for _, order := range orders {
		for seed := int64(1); seed <= 500; seed++ {
			h := newSim(t, []ikechild.SPI{spiA_FOR_B}, []ikechild.SPI{spiB_FOR_A})
			h.startRekeys(order.a, order.b)
			rng := rand.New(rand.NewSource(seed*104729 + int64(len(order.name))))
			drained := false
			for step := 0; step < 4096; step++ {
				na, nb := h.inboxLen("A"), h.inboxLen("B")
				if na == 0 && nb == 0 {
					drained = true
					break
				}
				choices := make([]string, 0, 2)
				if na > 0 {
					choices = append(choices, "A")
				}
				if nb > 0 {
					choices = append(choices, "B")
				}
				to := choices[rng.Intn(len(choices))]
				h.deliver(to, rng.Intn(h.inboxLen(to)))
			}
			if !drained {
				t.Fatalf("%s seed %d did not drain (A=%d B=%d)", order.name, seed, h.inboxLen("A"), h.inboxLen("B"))
			}
			assertConverged(t, h, order.want)
			if seed%100 == 0 {
				probeWinnerTraffic(t, h, order.want)
			}
		}
	}
}
