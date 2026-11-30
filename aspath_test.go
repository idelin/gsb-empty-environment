package bgp

import (
	"errors"
	"net/netip"
	"reflect"
	"testing"
)

func seq(asns ...uint32) ASSegment {
	return ASSegment{Type: ASSequence, ASNs: append([]uint32(nil), asns...)}
}

func asSet(asns ...uint32) ASSegment {
	return ASSegment{Type: ASSet, ASNs: append([]uint32(nil), asns...)}
}

func confedSeq(asns ...uint32) ASSegment {
	return ASSegment{Type: ASConfedSequence, ASNs: append([]uint32(nil), asns...)}
}

func TestASPathEncodeParse(t *testing.T) {
	original := ASPath{
		confedSeq(64512),
		seq(65000, 70000),
		asSet(65001, 65002),
	}
	encoded, err := original.Encode(true)
	if err != nil {
		t.Fatalf("Encode: %v", err)
	}
	decoded, err := ParseASPath(encoded, true)
	if err != nil {
		t.Fatalf("ParseASPath: %v", err)
	}
	if !reflect.DeepEqual(original, decoded) {
		t.Fatalf("round trip mismatch\nwant: %#v\ngot:  %#v", original, decoded)
	}

	encoded, err = original.Encode(false)
	if err != nil {
		t.Fatalf("Encode 2-octet: %v", err)
	}
	decoded, err = ParseASPath(encoded, false)
	if err != nil {
		t.Fatalf("ParseASPath 2-octet: %v", err)
	}
	if got := decoded.ASNumbers(); !reflect.DeepEqual(got, []uint32{64512, 65000, AS_TRANS, 65001, 65002}) {
		t.Fatalf("2-octet encoding did not substitute AS_TRANS: %v", got)
	}
}

func TestParseASPathRejectsMalformedSegments(t *testing.T) {
	tests := [][]byte{
		{byte(ASSequence)},
		{byte(ASSequence), 0},
		{byte(ASSequence), 2, 0, 1},
		{9, 1, 0, 1},
	}
	for _, data := range tests {
		if _, err := ParseASPath(data, false); err == nil {
			t.Fatalf("expected malformed AS path %x to fail", data)
		}
	}
	confederated := []byte{byte(ASConfedSequence), 1, 0, 0, 0, 1}
	path, err := ParseAS4Path(confederated)
	if err != nil {
		t.Fatalf("ParseAS4Path: %v", err)
	}
	if len(path) != 0 {
		t.Fatalf("AS4_PATH confederation segment was not discarded: %#v", path)
	}
	if _, err := ParseAS4PathStrict(confederated); err == nil {
		t.Fatal("ParseAS4PathStrict accepted a confederation segment")
	}
}

func TestMergeAS4PathRFC6793(t *testing.T) {
	tests := []struct {
		name   string
		asPath ASPath
		as4    ASPath
		want   ASPath
		used   bool
	}{
		{
			name:   "four-octet origin across two old routers",
			asPath: ASPath{seq(65000, AS_TRANS, AS_TRANS)},
			as4:    ASPath{seq(70000, 80000)},
			want:   ASPath{seq(65000, 70000, 80000)},
			used:   true,
		},
		{
			name:   "ignore AS4_PATH when AS_PATH has fewer hops",
			asPath: ASPath{seq(65000, AS_TRANS)},
			as4:    ASPath{seq(70000, 80000, 90000)},
			want:   ASPath{seq(65000, AS_TRANS)},
			used:   false,
		},
		{
			name:   "AS_SET counts as one and tail replacement drops it",
			asPath: ASPath{seq(65000, 65001), asSet(AS_TRANS, 65002), seq(65003)},
			as4:    ASPath{seq(70000, 80000)},
			want:   ASPath{seq(65000, 65001, 70000, 80000)},
			used:   true,
		},
		{
			name:   "AS_SET retained as one replacement unit",
			asPath: ASPath{seq(65000, 65001), asSet(AS_TRANS, 65002), seq(65003)},
			as4:    ASPath{seq(70000)},
			want:   ASPath{seq(65000, 65001), asSet(AS_TRANS, 65002), seq(70000)},
			used:   true,
		},
		{
			name:   "confederation segments count zero and are retained",
			asPath: ASPath{confedSeq(64512), seq(65000, AS_TRANS), seq(65003)},
			as4:    ASPath{seq(70000)},
			want:   ASPath{confedSeq(64512), seq(65000, AS_TRANS, 70000)},
			used:   true,
		},
		{
			name:   "confederation segment in replaced tail is not prepended",
			asPath: ASPath{seq(65000, AS_TRANS), seq(65003), confedSeq(64512)},
			as4:    ASPath{seq(70000)},
			want:   ASPath{seq(65000, AS_TRANS, 70000)},
			used:   true,
		},
		{
			name:   "empty AS4_PATH is ignored",
			asPath: ASPath{seq(65000, AS_TRANS)},
			as4:    nil,
			want:   ASPath{seq(65000, AS_TRANS)},
			used:   false,
		},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			got, used := MergeAS4Path(test.asPath, test.as4)
			if used != test.used {
				t.Fatalf("used = %v, want %v", used, test.used)
			}
			if !reflect.DeepEqual(got, test.want) {
				t.Fatalf("merge mismatch\nwant: %#v\ngot:  %#v", test.want, got)
			}
		})
	}
}

func TestASPathLengthCountsSetsAndIgnoresConfederations(t *testing.T) {
	path := ASPath{
		confedSeq(64512),
		seq(65000, 65001, 65002),
		asSet(65003, 65004, 65005),
		{Type: ASConfedSet, ASNs: []uint32{64513}},
	}
	if got := path.Length(); got != 4 {
		t.Fatalf("Length = %d, want 4", got)
	}
}

func TestAggregatorReconstruction(t *testing.T) {
	address := netip.MustParseAddr("192.0.2.9")
	twoOctet, err := (Aggregator{ASN: 65000, Address: address}).Encode(false)
	if err != nil {
		t.Fatalf("encode AGGREGATOR: %v", err)
	}
	trans, err := (Aggregator{ASN: AS_TRANS, Address: address}).Encode(false)
	if err != nil {
		t.Fatalf("encode AS_TRANS AGGREGATOR: %v", err)
	}
	fourOctet, err := (Aggregator{ASN: 70000, Address: address}).Encode(true)
	if err != nil {
		t.Fatalf("encode AS4_AGGREGATOR: %v", err)
	}
	as4Attr := pathAttribute(AttrOptional|AttrTransitive, AttrAS4Aggregator, fourOctet)

	t.Run("non AS_TRANS discards AS4_AGGREGATOR", func(t *testing.T) {
		attrs := []PathAttribute{
			pathAttribute(AttrOptional|AttrTransitive, AttrAggregator, twoOctet),
			as4Attr,
		}
		parsed, err := MergeAS4Attributes(attrs, 0)
		if err != nil {
			t.Fatal(err)
		}
		if parsed.Aggregator == nil || parsed.Aggregator.ASN != 65000 {
			t.Fatalf("unexpected AGGREGATOR: %#v", parsed.Aggregator)
		}
		if parsed.AS4Aggregator != nil {
			t.Fatal("AS4_AGGREGATOR was not discarded")
		}
	})

	t.Run("AS_TRANS is replaced by AS4_AGGREGATOR", func(t *testing.T) {
		attrs := []PathAttribute{
			pathAttribute(AttrOptional|AttrTransitive, AttrAggregator, trans),
			as4Attr,
		}
		parsed, err := MergeAS4Attributes(attrs, 0)
		if err != nil {
			t.Fatal(err)
		}
		if parsed.Aggregator == nil || parsed.Aggregator.ASN != 70000 {
			t.Fatalf("unexpected reconstructed AGGREGATOR: %#v", parsed.Aggregator)
		}
		if parsed.AS4Aggregator != nil {
			t.Fatal("AS4_AGGREGATOR was not consumed")
		}
	})

	t.Run("AS4_AGGREGATOR without AGGREGATOR is ignored", func(t *testing.T) {
		parsed, err := MergeAS4Attributes([]PathAttribute{as4Attr}, 0)
		if err != nil {
			t.Fatal(err)
		}
		if parsed.Aggregator != nil || parsed.AS4Aggregator != nil {
			t.Fatalf("unexpected aggregator state: %#v %#v", parsed.Aggregator, parsed.AS4Aggregator)
		}
	})
}

func TestMergeAS4DetectsLocalASLoop(t *testing.T) {
	t.Run("merged path", func(t *testing.T) {
		asPath, err := EncodeASPath(ASPath{seq(65000, AS_TRANS)}, false)
		if err != nil {
			t.Fatal(err)
		}
		as4Path, err := EncodeASPath(ASPath{seq(70000)}, true)
		if err != nil {
			t.Fatal(err)
		}
		attrs := []PathAttribute{
			pathAttribute(AttrTransitive, AttrASPath, asPath),
			pathAttribute(AttrOptional|AttrTransitive, AttrAS4Path, as4Path),
		}
		if _, err := MergeAS4Attributes(attrs, 70000); !errors.Is(err, ErrASLoop) {
			t.Fatalf("MergeAS4Attributes error = %v, want ErrASLoop", err)
		}
	})

	t.Run("ignored AS4_PATH does not cause a loop", func(t *testing.T) {
		asPath, err := EncodeASPath(ASPath{seq(65000, AS_TRANS)}, false)
		if err != nil {
			t.Fatal(err)
		}
		as4Path, err := EncodeASPath(ASPath{seq(70000, 80000, 90000)}, true)
		if err != nil {
			t.Fatal(err)
		}
		attrs := []PathAttribute{
			pathAttribute(AttrTransitive, AttrASPath, asPath),
			pathAttribute(AttrOptional|AttrTransitive, AttrAS4Path, as4Path),
		}
		if _, err := MergeAS4Attributes(attrs, 70000); err != nil {
			t.Fatalf("ignored AS4_PATH caused error: %v", err)
		}
	})
}

func TestParseAttributesRejectsBadLengths(t *testing.T) {
	tests := []PathAttribute{
		pathAttribute(AttrTransitive, AttrOrigin, nil),
		pathAttribute(AttrTransitive, AttrOrigin, []byte{0, 1}),
		pathAttribute(AttrTransitive, AttrASPath, []byte{byte(ASSequence), 2, 0}),
		pathAttribute(AttrTransitive, AttrNextHop, []byte{192, 0, 2}),
		pathAttribute(AttrOptional|AttrTransitive, AttrMED, []byte{0, 0, 0}),
		pathAttribute(AttrTransitive, AttrLocalPref, []byte{0, 0, 0, 0, 0}),
		pathAttribute(AttrOptional|AttrTransitive, AttrAggregator, make([]byte, 5)),
		pathAttribute(AttrOptional|AttrTransitive, AttrAS4Aggregator, make([]byte, 7)),
		pathAttribute(AttrOptional|AttrTransitive, AttrClusterList, []byte{1, 2, 3}),
	}
	for i, attr := range tests {
		if _, err := ParseAttributes([]PathAttribute{attr}); err == nil {
			t.Fatalf("attribute case %d was accepted", i)
		}
	}
}
