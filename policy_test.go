package pcepsec

import (
	"net/netip"
	"testing"
)

func parseTestPath(t *testing.T, eroObject, xroObject []byte) (*ERO, *XRO) {
	t.Helper()
	objects := [][]byte{eroObject}
	if xroObject != nil {
		objects = append(objects, xroObject)
	}
	message, err := DecodeFrame(testFrame(t, MsgPCUpd, objects...))
	if err != nil {
		t.Fatalf("path fixture failed to decode: %v", err)
	}
	var ero *ERO
	var xro *XRO
	for _, object := range message.Objects {
		switch object.Class {
		case ClassERO:
			ero, err = ParseERO(object)
		case ClassXRO:
			xro, err = ParseXRO(object)
		}
		if err != nil {
			t.Fatalf("path fixture failed to parse: %v", err)
		}
	}
	return ero, xro
}

func TestValidatePathRejectsXROExcludedPrefix(t *testing.T) {
	ero, xro := parseTestPath(t,
		testEROObject(t, []string{"10.1.2.3/32"}, nil),
		testXROObject(t, false, []string{"10.0.0.0/8"}, nil),
	)
	if err := ValidatePath(TenantPolicy{}, ero, xro); err == nil {
		t.Fatal("ERO hop inside XRO prefix must be rejected")
	} else {
		assertPCErrCode(t, err, ErrorTypePolicyViolation)
	}

	ero, xro = parseTestPath(t,
		testEROObject(t, []string{"192.0.2.1/32"}, nil),
		testXROObject(t, false, []string{"10.0.0.0/8"}, nil),
	)
	if err := ValidatePath(TenantPolicy{}, ero, xro); err != nil {
		t.Fatalf("disjoint ERO should pass: %v", err)
	}
}

func TestValidatePathRejectsTenantExcludedPrefix(t *testing.T) {
	prefix, err := netip.ParsePrefix("172.16.0.0/12")
	if err != nil {
		t.Fatal(err)
	}
	ero, _ := parseTestPath(t,
		testEROObject(t, []string{"172.16.10.1/32"}, nil),
		nil,
	)
	policy := TenantPolicy{ExcludedPrefixes: []netip.Prefix{prefix}}
	if err := ValidatePath(policy, ero, nil); err == nil {
		t.Fatal("tenant-excluded prefix must be rejected")
	} else {
		assertPCErrCode(t, err, ErrorTypePolicyViolation)
	}
}

func TestValidatePathRejectsExcludedAS(t *testing.T) {
	ero, _ := parseTestPath(t,
		testEROObject(t, nil, []uint16{64512}),
		nil,
	)
	if err := ValidatePath(TenantPolicy{ExcludedASNs: []uint32{64512}}, ero, nil); err == nil {
		t.Fatal("tenant-excluded AS must be rejected")
	} else {
		assertPCErrCode(t, err, ErrorTypePolicyViolation)
	}

	ero, xro := parseTestPath(t,
		testEROObject(t, nil, []uint16{64513}),
		testXROObject(t, false, nil, []uint16{64513}),
	)
	if err := ValidatePath(TenantPolicy{}, ero, xro); err == nil {
		t.Fatal("XRO-excluded AS must be rejected")
	} else {
		assertPCErrCode(t, err, ErrorTypePolicyViolation)
	}
}

func TestValidatePathDetectsExplicitLoop(t *testing.T) {
	ero, _ := parseTestPath(t,
		testEROObject(t, []string{"192.0.2.1/32", "192.0.2.1/32"}, nil),
		nil,
	)
	if err := ValidatePath(TenantPolicy{}, ero, nil); err == nil {
		t.Fatal("repeated explicit hop must be rejected")
	} else {
		assertPCErrCode(t, err, ErrorTypePolicyViolation)
	}
}

func TestPCUpdPathPolicyViolationDoesNotReserveSRP(t *testing.T) {
	manager := NewManager()
	if err := manager.AddSession("session-1", "tenant-a", "pcc-a"); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.ProcessFrame("session-1",
		testFrame(t, MsgOpen, testOpenObject(t, CapabilityFlagU))); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.ProcessFrame("session-1",
		testFrame(t, MsgPCRpt, testLSPObject(t, 42, true, ""))); err != nil {
		t.Fatal(err)
	}
	prefix, err := netip.ParsePrefix("192.168.0.0/16")
	if err != nil {
		t.Fatal(err)
	}
	if err := manager.SetTenantPolicy("tenant-a", TenantPolicy{
		ExcludedPrefixes: []netip.Prefix{prefix},
	}); err != nil {
		t.Fatal(err)
	}

	badUpdate := testFrame(t, MsgPCUpd,
		testSRPObject(t, 5),
		testLSPObject(t, 42, true, ""),
		testEROObject(t, []string{"192.168.1.1/32"}, nil),
	)
	if _, err := manager.ProcessFrame("session-1", badUpdate); err == nil {
		t.Fatal("PCUpd with tenant-excluded ERO must be rejected")
	} else {
		assertPCErrCode(t, err, ErrorTypePolicyViolation)
	}
	if pending := manager.PendingSRPIDs("session-1"); len(pending) != 0 {
		t.Fatalf("failed update reserved SRP IDs: %v", pending)
	}

	badXRO := testFrame(t, MsgPCUpd,
		testSRPObject(t, 6),
		testLSPObject(t, 42, true, ""),
		testEROObject(t, []string{"10.1.2.3/32"}, nil),
		testXROObject(t, false, []string{"10.0.0.0/8"}, nil),
	)
	if _, err := manager.ProcessFrame("session-1", badXRO); err == nil {
		t.Fatal("PCUpd ERO violating XRO must be rejected")
	} else {
		assertPCErrCode(t, err, ErrorTypePolicyViolation)
	}

	goodUpdate := testFrame(t, MsgPCUpd,
		testSRPObject(t, 7),
		testLSPObject(t, 42, true, ""),
		testEROObject(t, []string{"203.0.113.1/32"}, nil),
	)
	if _, err := manager.ProcessFrame("session-1", goodUpdate); err != nil {
		t.Fatalf("compliant update rejected: %v", err)
	}
}
