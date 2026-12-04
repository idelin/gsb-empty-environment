package ndp

import (
	"net"
	"reflect"
	"testing"
	"time"
)

func TestDuplicateAddressDetection(t *testing.T) {
	clock := NewManualClock(testEpoch)
	var solicitations []NeighborSolicitation
	cfg := DADConfig{
		Clock:               clock,
		RetransTimer:        time.Second,
		MaxMulticastSolicit: 3,
		SendSolicitation: func(ns NeighborSolicitation) {
			solicitations = append(solicitations, ns)
		},
	}
	target := mustIP(t, "2001:db8::dad")
	detector, err := NewDAD(target, testMAC1, cfg)
	if err != nil {
		t.Fatalf("NewDAD: %v", err)
	}
	if err := detector.Start(); err != nil {
		t.Fatalf("Start: %v", err)
	}
	if detector.Status() != DAD_PROBING || detector.ProbesSent() != 1 {
		t.Fatalf("initial DAD status/probes = %v/%d", detector.Status(), detector.ProbesSent())
	}
	if len(solicitations) != 1 {
		t.Fatalf("solicitations = %d, want 1", len(solicitations))
	}
	wantDestination := mustIP(t, "ff02::1:ff00:0dad")
	if !reflect.DeepEqual(solicitations[0].Target, target) ||
		!reflect.DeepEqual(solicitations[0].Destination, wantDestination) ||
		solicitations[0].Unicast ||
		!solicitations[0].Source.IsUnspecified() {
		t.Fatalf("DAD NS = %+v", solicitations[0])
	}

	clock.Advance(time.Second)
	detector.Tick()
	clock.Advance(time.Second)
	detector.Tick()
	if len(solicitations) != 3 {
		t.Fatalf("solicitations = %d, want 3", len(solicitations))
	}
	if detector.Status() != DAD_PROBING {
		t.Fatalf("status before final timer = %v, want DAD_PROBING", detector.Status())
	}
	clock.Advance(time.Second)
	detector.Tick()
	if detector.Status() != DAD_UNIQUE {
		t.Fatalf("final status = %v, want DAD_UNIQUE", detector.Status())
	}
	if len(solicitations) != 3 {
		t.Fatalf("solicitations = %d, want no fourth probe", len(solicitations))
	}
}

func TestDuplicateAddressDetectionConflict(t *testing.T) {
	clock := NewManualClock(testEpoch)
	target := mustIP(t, "2001:db8::dad")
	var callbackTargets []string
	detector, err := NewDAD(target, testMAC1, DADConfig{
		Clock: clock,
		OnDuplicate: func(target net.IP) {
			callbackTargets = append(callbackTargets, target.String())
		},
	})
	if err != nil {
		t.Fatalf("NewDAD: %v", err)
	}
	if err := detector.Start(); err != nil {
		t.Fatalf("Start: %v", err)
	}

	if !detector.ObserveNS(NS{Target: target, Source: mustIP(t, "2001:db8::dead")}) {
		t.Fatal("competing NS did not report a duplicate")
	}
	if detector.Status() != DAD_DUPLICATE {
		t.Fatalf("status = %v, want DAD_DUPLICATE", detector.Status())
	}
	if len(callbackTargets) != 1 || callbackTargets[0] != target.String() {
		t.Fatalf("duplicate callbacks = %v", callbackTargets)
	}

	other, err := NewDAD(target, testMAC1, DADConfig{Clock: clock})
	if err != nil {
		t.Fatalf("NewDAD: %v", err)
	}
	if err := other.Start(); err != nil {
		t.Fatalf("Start: %v", err)
	}
	if !other.ObserveNA(NA{
		Target:                 target,
		TargetLinkLayerAddress: testMAC2,
	}) {
		t.Fatal("competing NA did not report a duplicate")
	}
}
