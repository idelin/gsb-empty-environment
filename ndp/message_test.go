package ndp

import (
	"errors"
	"reflect"
	"testing"
)

func TestNeighborAdvertisementWireFlags(t *testing.T) {
	target := mustIP(t, "2001:db8::100")
	for mask := 0; mask < 8; mask++ {
		mask := mask
		t.Run(flagMaskName(mask), func(t *testing.T) {
			want := NA{
				Target:                 target,
				Router:                 mask&4 != 0,
				Solicited:              mask&2 != 0,
				Override:               mask&1 != 0,
				TargetLinkLayerAddress: testMAC1,
			}
			wire, err := MarshalNeighborAdvertisement(want)
			if err != nil {
				t.Fatalf("MarshalNeighborAdvertisement: %v", err)
			}
			if wire[0] != ICMPv6NeighborAdvertisement {
				t.Fatalf("type = %d", wire[0])
			}

			got, err := ParseNeighborAdvertisement(wire)
			if err != nil {
				t.Fatalf("ParseNeighborAdvertisement: %v", err)
			}
			if !reflect.DeepEqual(got.Target, target) ||
				got.Router != want.Router ||
				got.Solicited != want.Solicited ||
				got.Override != want.Override ||
				!reflect.DeepEqual(got.TargetLinkLayerAddress, testMAC1) {
				t.Fatalf("round trip = %+v, want %+v", got, want)
			}
		})
	}
}

func TestNeighborSolicitationWireSourceOption(t *testing.T) {
	ns := NS{
		Target:                 mustIP(t, "fe80::1"),
		SourceLinkLayerAddress: testMAC1,
	}
	wire, err := MarshalNeighborSolicitation(ns)
	if err != nil {
		t.Fatalf("MarshalNeighborSolicitation: %v", err)
	}
	if wire[0] != ICMPv6NeighborSolicitation {
		t.Fatalf("type = %d", wire[0])
	}
	if wire[24] != OptionSourceLinkLayerAddress || wire[25] != 1 {
		t.Fatalf("option header = %#x/%#x", wire[24], wire[25])
	}

	got, err := ParseNeighborSolicitation(wire)
	if err != nil {
		t.Fatalf("ParseNeighborSolicitation: %v", err)
	}
	if !reflect.DeepEqual(got.Target, ns.Target) ||
		!reflect.DeepEqual(got.SourceLinkLayerAddress, testMAC1) {
		t.Fatalf("round trip = %+v", got)
	}
}

func TestNeighborMessageMalformed(t *testing.T) {
	if _, err := ParseNeighborAdvertisement([]byte{ICMPv6NeighborAdvertisement}); !errors.Is(err, ErrMalformedMessage) {
		t.Fatalf("short NA error = %v", err)
	}
	if _, err := ParseNeighborSolicitation(make([]byte, 24)); !errors.Is(err, ErrUnexpectedType) {
		t.Fatalf("wrong type error = %v", err)
	}

	na, err := MarshalNeighborAdvertisement(NA{
		Target: mustIP(t, "2001:db8::1"),
	})
	if err != nil {
		t.Fatalf("MarshalNeighborAdvertisement: %v", err)
	}
	na = append(na, 0, 0, 0, 0, 0, 0, 0, 0)
	if _, err := ParseNeighborAdvertisement(na); !errors.Is(err, ErrMalformedMessage) {
		t.Fatalf("zero option length error = %v", err)
	}
}
