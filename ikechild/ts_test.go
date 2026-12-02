package ikechild_test

import (
	"reflect"
	"testing"

	"prescreen.local/ps-ffecf0f8fb/ikechild"
)

func TestIntersectTS(t *testing.T) {
	tests := []struct {
		name   string
		a      ikechild.TrafficSelector
		b      ikechild.TrafficSelector
		want   *ikechild.TrafficSelector
		wantOK bool
	}{
		{
			name:   "partial v4 address and port overlap",
			a:      ikechild.MustIPv4TS(0, "10.0.0.0", "10.0.0.255", 0, 65535),
			b:      ikechild.MustIPv4TS(6, "10.0.0.128", "10.0.1.255", 1500, 2500),
			wantOK: true,
			want:   ptr(ikechild.MustIPv4TS(6, "10.0.0.128", "10.0.0.255", 1500, 2500)),
		},
		{
			name:   "protocol wildcard resolved",
			a:      ikechild.MustIPv4TS(0, "192.168.1.0", "192.168.1.255", 0, 65535),
			b:      ikechild.MustIPv4TS(17, "192.168.1.10", "192.168.1.10", 53, 53),
			wantOK: true,
			want:   ptr(ikechild.MustIPv4TS(17, "192.168.1.10", "192.168.1.10", 53, 53)),
		},
		{
			name:   "address ranges disjoint",
			a:      ikechild.MustIPv4TS(0, "10.0.0.0", "10.0.0.255", 0, 65535),
			b:      ikechild.MustIPv4TS(0, "10.0.1.0", "10.0.1.255", 0, 65535),
			wantOK: false,
		},
		{
			name:   "port ranges disjoint",
			a:      ikechild.MustIPv4TS(6, "10.0.0.0", "10.0.0.255", 1000, 2000),
			b:      ikechild.MustIPv4TS(6, "10.0.0.0", "10.0.0.255", 3000, 4000),
			wantOK: false,
		},
		{
			name:   "protocol mismatch",
			a:      ikechild.MustIPv4TS(6, "10.0.0.0", "10.0.0.255", 0, 65535),
			b:      ikechild.MustIPv4TS(17, "10.0.0.0", "10.0.0.255", 0, 65535),
			wantOK: false,
		},
		{
			name:   "address family mismatch",
			a:      ikechild.MustIPv4TS(0, "10.0.0.0", "10.0.0.255", 0, 65535),
			b:      ikechild.MustIPv6TS(0, "2001:db8::", "2001:db8::ffff", 0, 65535),
			wantOK: false,
		},
	}
	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			got, ok := ikechild.IntersectTS(tc.a, tc.b)
			if ok != tc.wantOK {
				t.Fatalf("ok=%v want %v (got %+v)", ok, tc.wantOK, got)
			}
			if tc.want != nil && !sameTS(got, *tc.want) {
				t.Fatalf("intersection=%s want %s", got, *tc.want)
			}
		})
	}
}

func TestNarrowSelectors(t *testing.T) {
	proposed := []ikechild.TrafficSelector{
		ikechild.MustIPv4TS(6, "10.0.1.0", "10.0.1.255", 1024, 65535),
		ikechild.MustIPv4TS(17, "10.0.2.0", "10.0.2.255", 0, 1000),
	}
	policy := []ikechild.TrafficSelector{
		ikechild.MustIPv4TS(0, "10.0.0.0", "10.0.255.255", 0, 65535),
	}
	narrowed := ikechild.NarrowSelectors(proposed, policy)
	if len(narrowed) != 2 {
		t.Fatalf("len(narrowed)=%d want 2: %+v", len(narrowed), narrowed)
	}
	if !sameTS(narrowed[0], proposed[0]) || !sameTS(narrowed[1], proposed[1]) {
		t.Fatalf("narrowed set does not equal proposed subsets: %+v", narrowed)
	}

	// No overlap yields nil.
	none := ikechild.NarrowSelectors(
		[]ikechild.TrafficSelector{ikechild.MustIPv4TS(0, "192.168.0.0", "192.168.255.255", 0, 65535)},
		[]ikechild.TrafficSelector{ikechild.MustIPv4TS(0, "10.0.0.0", "10.255.255.255", 0, 65535)},
	)
	if none != nil {
		t.Fatalf("expected nil narrowing, got %+v", none)
	}

	// Empty policy accepts the proposal unchanged (defensive default).
	passthrough := ikechild.NarrowSelectors(proposed, nil)
	if !reflect.DeepEqual(passthrough, proposed) {
		t.Fatalf("empty policy should passthrough: %+v", passthrough)
	}

	// Duplicate intersections collapse.
	dup := ikechild.NarrowSelectors(
		[]ikechild.TrafficSelector{ikechild.AnyIPv4()},
		[]ikechild.TrafficSelector{ikechild.AnyIPv4(), ikechild.AnyIPv4()},
	)
	if len(dup) != 1 {
		t.Fatalf("dedup expected 1 selector, got %d", len(dup))
	}
}

func ptr[T any](v T) *T { return &v }

func sameTS(a, b ikechild.TrafficSelector) bool {
	return a.Family() == b.Family() &&
		a.Protocol == b.Protocol &&
		a.StartPort == b.StartPort &&
		a.EndPort == b.EndPort &&
		a.StartIP.Equal(b.StartIP) &&
		a.EndIP.Equal(b.EndIP)
}
