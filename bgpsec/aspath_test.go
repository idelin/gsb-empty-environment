package bgpsec_test

import (
	"bytes"
	"errors"
	"testing"

	"formal.local/w30-06ea172fa2/bgpsec"
)

func TestFourOctetASPathParsing(t *testing.T) {
	attrs := bytes.NewBuffer(originAttr())
	attrs.Write(asPathAttr(4, bgpsec.ASSegment{
		Type: bgpsec.ASSequence,
		ASNs: []uint32{4200000000, 4200000001, 64500},
	}))
	attrs.Write(nextHopAttr("10.0.0.1"))
	msg := buildUpdate(nil, attrs.Bytes(),
		bgpsec.EncodePrefix(mustPrefix("192.0.2.0/24")))

	update, err := bgpsec.ParseUpdate(msg)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	path := update.EffectiveASPath
	if len(path) != 1 || path[0].Type != bgpsec.ASSequence {
		t.Fatalf("bad path: %#v", path)
	}
	want := []uint32{4200000000, 4200000001, 64500}
	for i, asn := range want {
		if path[0].ASNs[i] != asn {
			t.Fatalf("ASN[%d] = %d, want %d", i, path[0].ASNs[i], asn)
		}
	}
	if update.OriginAS != 64500 {
		t.Fatalf("origin = %d, want 64500", update.OriginAS)
	}
}

func TestAS4PathMerging(t *testing.T) {
	// 2-octet AS_PATH carries AS_TRANS (23456) placeholders; AS4_PATH holds
	// the real 4-octet leading sequence.
	asTrans := uint32(23456)
	attrs := bytes.NewBuffer(originAttr())
	attrs.Write(asPathAttr(2,
		bgpsec.ASSegment{Type: bgpsec.ASSequence, ASNs: []uint32{asTrans, asTrans}},
		bgpsec.ASSegment{Type: bgpsec.ASSequence, ASNs: []uint32{64500}},
	))
	attrs.Write(as4PathAttr(bgpsec.ASSegment{
		Type: bgpsec.ASSequence,
		ASNs: []uint32{4200000000, 4200000001},
	}))
	attrs.Write(nextHopAttr("10.0.0.1"))
	msg := buildUpdate(nil, attrs.Bytes(),
		bgpsec.EncodePrefix(mustPrefix("192.0.2.0/24")))

	update, err := bgpsec.ParseUpdate(msg)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if update.ASNWidth != bgpsec.ASNWidth2 {
		t.Fatalf("auto width = %d, want 2 due to AS4_PATH", update.ASNWidth)
	}
	path := update.EffectiveASPath
	if len(path) != 2 {
		t.Fatalf("merged path segments = %d, want 2: %#v", len(path), path)
	}
	wantFirst := []uint32{4200000000, 4200000001}
	for i, asn := range wantFirst {
		if path[0].ASNs[i] != asn {
			t.Fatalf("merged AS4 ASN[%d] = %d, want %d", i, path[0].ASNs[i], asn)
		}
	}
	if path[1].ASNs[0] != 64500 {
		t.Fatalf("trailing ASN = %d, want 64500", path[1].ASNs[0])
	}
	if update.OriginAS != 64500 {
		t.Fatalf("origin = %d, want 64500", update.OriginAS)
	}
}

func TestLocalASLoopDetection(t *testing.T) {
	attrs := bytes.NewBuffer(originAttr())
	attrs.Write(asPathAttr(4, bgpsec.ASSegment{
		Type: bgpsec.ASSequence, ASNs: []uint32{64510, 64520, 64530},
	}))
	attrs.Write(nextHopAttr("10.0.0.1"))
	msg := buildUpdate(nil, attrs.Bytes(),
		bgpsec.EncodePrefix(mustPrefix("192.0.2.0/24")))

	if _, err := bgpsec.ParseUpdate(msg, bgpsec.WithLocalASN(64520)); !errors.Is(err, bgpsec.ErrASLoop) {
		t.Fatalf("expected ErrASLoop, got %v", err)
	}

	// A different local AS must pass.
	update, err := bgpsec.ParseUpdate(msg, bgpsec.WithLocalASN(64999))
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if update.OriginAS != 64530 {
		t.Fatalf("origin = %d, want 64530", update.OriginAS)
	}
}

func TestASSetPolicyAndOrigin(t *testing.T) {
	attrs := bytes.NewBuffer(originAttr())
	attrs.Write(asPathAttr(4,
		bgpsec.ASSegment{Type: bgpsec.ASSequence, ASNs: []uint32{64510}},
		bgpsec.ASSegment{Type: bgpsec.ASSet, ASNs: []uint32{64520, 64530}},
	))
	attrs.Write(nextHopAttr("10.0.0.1"))
	msg := buildUpdate(nil, attrs.Bytes(),
		bgpsec.EncodePrefix(mustPrefix("192.0.2.0/24")))

	t.Run("rejected by policy", func(t *testing.T) {
		if _, err := bgpsec.ParseUpdate(msg, bgpsec.RejectASSet()); !errors.Is(err, bgpsec.ErrASSetRejected) {
			t.Fatalf("expected ErrASSetRejected, got %v", err)
		}
	})

	t.Run("allowed but origin unresolvable", func(t *testing.T) {
		update, err := bgpsec.ParseUpdate(msg)
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if !update.ContainsASSet {
			t.Fatal("expected ContainsASSet=true")
		}
		if update.HasOriginAS {
			t.Fatalf("AS_SET tail must not yield a single origin, got %d", update.OriginAS)
		}
	})
}

func TestMalformedASPath(t *testing.T) {
	// Zero-count segment.
	bad := attrHeader(0x40, bgpsec.AttrASPath, 2)
	bad = append(bad, byte(bgpsec.ASSequence), 0)
	if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); !errors.Is(err, bgpsec.ErrBadASPath) {
		t.Fatalf("expected ErrBadASPath, got %v", err)
	}

	// Unknown segment type.
	bad = attrHeader(0x40, bgpsec.AttrASPath, 3)
	bad = append(bad, 9, 1, 0)
	if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); !errors.Is(err, bgpsec.ErrBadASPath) {
		t.Fatalf("expected ErrBadASPath, got %v", err)
	}

	// Truncated 4-octet AS value.
	bad = attrHeader(0x40, bgpsec.AttrASPath, 4)
	bad = append(bad, byte(bgpsec.ASSequence), 1, 1, 2)
	if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); !errors.Is(err, bgpsec.ErrBadASPath) {
		t.Fatalf("expected ErrBadASPath, got %v", err)
	}
}

func TestAS4PathWithoutSequenceFallback(t *testing.T) {
	// 2-octet path contains only an AS_SET (no leading AS_SEQUENCE); the
	// AS4_PATH must be prepended rather than spliced.
	attrs := bytes.NewBuffer(originAttr())
	attrs.Write(asPathAttr(2,
		bgpsec.ASSegment{Type: bgpsec.ASSet, ASNs: []uint32{64500, 64501}},
	))
	attrs.Write(as4PathAttr(bgpsec.ASSegment{
		Type: bgpsec.ASSequence, ASNs: []uint32{4200000000},
	}))
	attrs.Write(nextHopAttr("10.0.0.1"))
	msg := buildUpdate(nil, attrs.Bytes(),
		bgpsec.EncodePrefix(mustPrefix("192.0.2.0/24")))

	update, err := bgpsec.ParseUpdate(msg)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	path := update.EffectiveASPath
	if len(path) != 2 || path[0].Type != bgpsec.ASSequence ||
		path[0].ASNs[0] != 4200000000 || path[1].Type != bgpsec.ASSet {
		t.Fatalf("bad fallback merge: %#v", path)
	}
	if update.HasOriginAS {
		t.Fatal("AS_SET tail must not resolve a single origin")
	}
}

func TestEmptyASPathLocallyOriginated(t *testing.T) {
	// Zero-length AS_PATH is legal for a locally originated route; no origin
	// AS can be extracted but parsing succeeds.
	attrs := bytes.NewBuffer(originAttr())
	attrs.Write(attrHeader(0x40, bgpsec.AttrASPath, 0))
	attrs.Write(nextHopAttr("10.0.0.1"))
	msg := buildUpdate(nil, attrs.Bytes(),
		bgpsec.EncodePrefix(mustPrefix("192.0.2.0/24")))

	update, err := bgpsec.ParseUpdate(msg)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if update.HasOriginAS {
		t.Fatal("empty AS_PATH must not report an origin")
	}
}
