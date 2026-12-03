package dnstcp

import (
	"testing"
	"time"
)

func TestQuestionKeyCaseInsensitive(t *testing.T) {
	msg := buildQuery(0x1234, "Example.COM.", 1)
	key, err := QuestionKey(msg)
	if err != nil {
		t.Fatalf("QuestionKey: %v", err)
	}
	if key.id != 0x1234 || key.qtype != 1 {
		t.Fatalf("unexpected key: %+v", key)
	}
	want := string(encodeName("example.com."))
	if key.qname != want {
		t.Fatalf("qname not canonicalized: %x want %x", key.qname, want)
	}

	other, err := QuestionKey(buildQuery(0x1234, "example.com.", 1))
	if err != nil {
		t.Fatalf("QuestionKey: %v", err)
	}
	if other != key {
		t.Fatalf("case variants must share one slot key: %+v vs %+v", other, key)
	}

	diffType, _ := QuestionKey(buildQuery(0x1234, "example.com.", 28))
	if diffType == key {
		t.Fatal("different QTYPE must produce a different key")
	}
}

func TestQuestionKeyCompressionPointer(t *testing.T) {
	reply := buildReply(0x99, "compressed.test.", 1, 0)
	// Append an answer RR whose NAME is a compression pointer at the
	// question's QNAME offset (12), exercising pointer handling.
	reply[6] = 0
	reply[7] = 1 // ANCOUNT
	reply = append(reply, 0xC0, 0x0C)
	reply = appendU16(reply, 1)  // TYPE A
	reply = appendU16(reply, 1)  // CLASS IN
	reply = appendU32(reply, 60) // TTL
	reply = appendU16(reply, 4)  // RDLENGTH
	reply = append(reply, 1, 2, 3, 4)
	key, err := QuestionKey(reply)
	if err != nil {
		t.Fatalf("compressed question: %v", err)
	}
	if key.id != 0x99 || key.qname != string(encodeName("compressed.test.")) {
		t.Fatalf("unexpected key: %+v", key)
	}
}

func TestFindKeepaliveTimeoutValue(t *testing.T) {
	msg := AppendOPT(buildQuery(1, "ka.test.", 1), KeepaliveOPT(4096, 3200*time.Millisecond))
	ka, err := FindKeepalive(msg)
	if err != nil {
		t.Fatalf("FindKeepalive: %v", err)
	}
	if !ka.Present || !ka.HasTimeout || ka.Timeout != 320 {
		t.Fatalf("unexpected option: %+v", ka)
	}
	if ka.Duration() != 3200*time.Millisecond {
		t.Fatalf("duration conversion: %v", ka.Duration())
	}
}

func TestFindKeepaliveBareOption(t *testing.T) {
	msg := AppendOPT(buildQuery(1, "bare.test.", 1), KeepaliveOPT(4096, 0))
	ka, err := FindKeepalive(msg)
	if err != nil {
		t.Fatalf("FindKeepalive: %v", err)
	}
	if !ka.Present || ka.HasTimeout {
		t.Fatalf("bare option expected, got %+v", ka)
	}
	if HasOPT(msg) != true {
		t.Fatal("HasOPT should detect the OPT RR")
	}
}

func TestFindKeepaliveAbsent(t *testing.T) {
	ka, err := FindKeepalive(buildQuery(1, "none.test.", 1))
	if err != nil {
		t.Fatalf("FindKeepalive: %v", err)
	}
	if ka.Present {
		t.Fatalf("no option expected, got %+v", ka)
	}
}

func TestKeepaliveOptionDataRoundTrip(t *testing.T) {
	for _, d := range []time.Duration{0, 200 * time.Millisecond, 1000 * time.Millisecond, 1500 * time.Millisecond} {
		opt := KeepaliveOptionData(d)
		ka, ok, err := scanKeepaliveOptions(opt)
		if err != nil || !ok {
			t.Fatalf("d=%v: parse failed ok=%v err=%v", d, ok, err)
		}
		if d == 0 {
			if ka.HasTimeout {
				t.Fatal("zero duration must encode header-only option")
			}
			continue
		}
		if ka.Duration() != d {
			t.Fatalf("round trip: got %v want %v", ka.Duration(), d)
		}
	}
}
