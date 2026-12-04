package dnsupdate_test

import (
	"sync"
	"testing"

	"prescreen.local/ps-85d39c6b6b/dnsupdate"
)

// Concurrent transactions must serialize: each successful commit increments
// the serial exactly once, and losers of a CAS prerequisite fail with
// NXRRSET without corrupting zone state.
func TestConcurrentCASAtomicity(t *testing.T) {
	z := newTestZone()
	start := serialOf(z)

	const workers = 32
	var wg sync.WaitGroup
	var success, nxrrset int64
	var mu sync.Mutex

	for i := 0; i < workers; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			// Every worker first asserts the exact current RRset of a
			// counter name (absent initially), then creates it. Only one
			// worker can win the first round; subsequent rounds observe
			// the accumulated state.
			name := "counter." + testZone
			pre := []dnsupdate.RR{dnsupdate.NewRR(name, dnsupdate.TypeTXT, dnsupdate.ClassNONE, 0, nil)}
			txt, err := dnsupdate.NewTXT(name, dnsupdate.ClassIN, 300, "entry")
			if err != nil {
				t.Error(err)
				return
			}
			rc, _ := z.Apply(updateMsg(uint16(i+1), pre, []dnsupdate.RR{txt}))
			mu.Lock()
			switch rc {
			case dnsupdate.RcodeNoError:
				success++
			case dnsupdate.RcodeYXRrset:
				// Form 3 fails once the name exists; that is an expected
				// CAS loss, not corruption.
				nxrrset++
			default:
				t.Errorf("unexpected rcode %d", rc)
			}
			mu.Unlock()
		}(i)
	}
	wg.Wait()

	if success != 1 {
		t.Fatalf("exactly one create must win, got %d success / %d yxrrset", success, nxrrset)
	}
	if success+nxrrset != workers {
		t.Fatalf("every worker must resolve, got %d total", success+nxrrset)
	}
	if got := serialOf(z); got != start+1 {
		t.Fatalf("serial must advance once, got %d", got)
	}
	if got := z.LookupRRset("counter."+testZone, dnsupdate.TypeTXT); len(got) != 1 {
		t.Fatalf("counter RRset must contain exactly one record, got %d", len(got))
	}
}

// Concurrent appends to distinct names all succeed; the serial increments
// once per committed transaction and no records are lost.
func TestConcurrentDistinctAppends(t *testing.T) {
	z := newTestZone()
	start := serialOf(z)

	const workers = 40
	var wg sync.WaitGroup
	for i := 0; i < workers; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			rr, err := dnsupdate.NewA(
				"h"+itoa(i)+"."+testZone, dnsupdate.ClassIN, 300,
				"192.0.2."+itoa(i%250+1))
			if err != nil {
				t.Error(err)
				return
			}
			if rc, _ := z.Apply(updateMsg(uint16(i+100), nil, []dnsupdate.RR{rr})); rc != dnsupdate.RcodeNoError {
				t.Errorf("worker %d rcode %d", i, rc)
			}
		}(i)
	}
	wg.Wait()

	if serialOf(z) != start+workers {
		t.Fatalf("expected serial %d, got %d", start+workers, serialOf(z))
	}
	if len(z.IXFRHistory()) != workers {
		t.Fatalf("expected %d IXFR entries, got %d", workers, len(z.IXFRHistory()))
	}
	for i := 0; i < workers; i++ {
		if !z.NameExists("h" + itoa(i) + "." + testZone) {
			t.Fatalf("record from worker %d missing", i)
		}
	}
}

// Failed transactions under concurrency never leak partial state.
func TestConcurrentRollback(t *testing.T) {
	z := newTestZone()
	before := z.Snapshot()

	const workers = 20
	var wg sync.WaitGroup
	for i := 0; i < workers; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			good, _ := dnsupdate.NewA("rb."+testZone, dnsupdate.ClassIN, 300, "192.0.2.77")
			// Prescan violation: TTL above the SOA minimum.
			bad, _ := dnsupdate.NewA("rb2."+testZone, dnsupdate.ClassIN, 9999, "192.0.2.78")
			rc, ix := z.Apply(updateMsg(uint16(i+200), nil, []dnsupdate.RR{good, bad}))
			if rc != dnsupdate.RcodeRefused || ix != nil {
				t.Errorf("worker %d: rc=%d ix=%v", i, rc, ix)
			}
		}(i)
	}
	wg.Wait()

	assertSnapshotsEqual(t, before, z.Snapshot())
	if z.NameExists("rb."+testZone) || z.NameExists("rb2."+testZone) {
		t.Fatal("rolled-back records became visible")
	}
}

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	var buf [12]byte
	i := len(buf)
	for n > 0 {
		i--
		buf[i] = byte('0' + n%10)
		n /= 10
	}
	return string(buf[i:])
}
