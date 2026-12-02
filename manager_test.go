package pcepsec

import (
	"testing"
)

func assertPCErrCode(t *testing.T, err error, errorType uint8) {
	t.Helper()
	if err == nil {
		t.Fatal("expected an error")
	}
	pcepErr, ok := AsPCEPError(err)
	if !ok {
		t.Fatalf("expected PCEPError, got %T: %v", err, err)
	}
	if pcepErr.ErrorType != errorType {
		t.Fatalf("Error-Type = %d, want %d (%v)", pcepErr.ErrorType, errorType, err)
	}
}

func TestNormalOpenReportUpdateFlow(t *testing.T) {
	manager := NewManager()
	if err := manager.AddSession("session-1", "tenant-a", "pcc-a"); err != nil {
		t.Fatal(err)
	}

	if _, err := manager.ProcessFrame("session-1",
		testFrame(t, MsgOpen, testOpenObject(t, CapabilityFlagU|CapabilityFlagI))); err != nil {
		t.Fatalf("OPEN rejected: %v", err)
	}
	if _, err := manager.ProcessFrame("session-1",
		testFrame(t, MsgPCRpt, testLSPObject(t, 42, true, "blue"))); err != nil {
		t.Fatalf("PCRpt rejected: %v", err)
	}

	record, ok := manager.LookupLSP("tenant-a", "pcc-a", 42)
	if !ok || !record.Delegated || record.SymbolicPathName != "blue" {
		t.Fatalf("delegation was not recorded: %+v, ok=%v", record, ok)
	}

	update := testFrame(t, MsgPCUpd,
		testSRPObject(t, 7),
		testLSPObject(t, 42, true, "blue"),
	)
	if _, err := manager.ProcessFrame("session-1", update); err != nil {
		t.Fatalf("PCUpd rejected: %v", err)
	}
	if pending := manager.PendingSRPIDs("session-1"); len(pending) != 1 || pending[0] != 7 {
		t.Fatalf("pending SRP IDs = %v, want [7]", pending)
	}

	if _, err := manager.ProcessFrame("session-1", update); err == nil {
		t.Fatal("replayed unclosed SRP-ID must be rejected")
	} else {
		assertPCErrCode(t, err, ErrorTypeInvalidOperation)
	}

	closeReport := testFrame(t, MsgPCRpt,
		testSRPObject(t, 7),
		testLSPObject(t, 42, true, "blue"),
	)
	if _, err := manager.ProcessFrame("session-1", closeReport); err != nil {
		t.Fatalf("closing PCRpt rejected: %v", err)
	}
	if pending := manager.PendingSRPIDs("session-1"); len(pending) != 0 {
		t.Fatalf("pending SRP IDs after close = %v, want none", pending)
	}
	if _, err := manager.ProcessFrame("session-1", update); err != nil {
		t.Fatalf("SRP ID should be reusable after PCRpt closes it: %v", err)
	}
}

func TestPCUpdRejectsInvalidSRPID(t *testing.T) {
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

	for _, id := range []uint32{0, 0xffffffff} {
		update := testFrame(t, MsgPCUpd,
			testSRPObject(t, id),
			testLSPObject(t, 42, true, ""),
		)
		if _, err := manager.ProcessFrame("session-1", update); err == nil {
			t.Fatalf("SRP-ID %d must be rejected", id)
		} else {
			assertPCErrCode(t, err, ErrorTypeInvalidObject)
		}
	}
}

func TestPCUpdRejectsUndelegatedAndCrossTenantPLSPID(t *testing.T) {
	manager := NewManager()
	if err := manager.AddSession("session-a", "tenant-a", "pcc-a"); err != nil {
		t.Fatal(err)
	}
	if err := manager.AddSession("session-b", "tenant-b", "pcc-b"); err != nil {
		t.Fatal(err)
	}
	for _, session := range []string{"session-a", "session-b"} {
		if _, err := manager.ProcessFrame(session,
			testFrame(t, MsgOpen, testOpenObject(t, CapabilityFlagU))); err != nil {
			t.Fatal(err)
		}
	}

	if _, err := manager.ProcessFrame("session-a",
		testFrame(t, MsgPCRpt, testLSPObject(t, 42, true, ""))); err != nil {
		t.Fatal(err)
	}

	updateTenantB := testFrame(t, MsgPCUpd,
		testSRPObject(t, 1),
		testLSPObject(t, 42, true, ""),
	)
	if _, err := manager.ProcessFrame("session-b", updateTenantB); err == nil {
		t.Fatal("cross-tenant PLSP-ID update must be blocked")
	} else {
		assertPCErrCode(t, err, ErrorTypeInvalidOperation)
	}

	if _, err := manager.ProcessFrame("session-a",
		testFrame(t, MsgPCRpt, testLSPObject(t, 77, false, ""))); err != nil {
		t.Fatal(err)
	}
	updateUndelegated := testFrame(t, MsgPCUpd,
		testSRPObject(t, 2),
		testLSPObject(t, 77, false, ""),
	)
	if _, err := manager.ProcessFrame("session-a", updateUndelegated); err == nil {
		t.Fatal("non-delegated PLSP-ID update must be blocked")
	} else {
		assertPCErrCode(t, err, ErrorTypeInvalidOperation)
	}

	updateZero := testFrame(t, MsgPCUpd,
		testSRPObject(t, 3),
		testLSPObject(t, 0, true, ""),
	)
	if _, err := manager.ProcessFrame("session-a", updateZero); err == nil {
		t.Fatal("PLSP-ID 0 update must be blocked")
	} else {
		assertPCErrCode(t, err, ErrorTypeInvalidOperation)
	}
}

func TestCrossSessionDelegationHijackIsBlocked(t *testing.T) {
	manager := NewManager()
	if err := manager.AddSession("session-1", "tenant-a", "pcc-a"); err != nil {
		t.Fatal(err)
	}
	if err := manager.AddSession("session-2", "tenant-a", "pcc-a"); err != nil {
		t.Fatal(err)
	}
	for _, session := range []string{"session-1", "session-2"} {
		if _, err := manager.ProcessFrame(session,
			testFrame(t, MsgOpen, testOpenObject(t, CapabilityFlagU))); err != nil {
			t.Fatal(err)
		}
	}
	if _, err := manager.ProcessFrame("session-1",
		testFrame(t, MsgPCRpt, testLSPObject(t, 42, true, ""))); err != nil {
		t.Fatal(err)
	}

	update := testFrame(t, MsgPCUpd,
		testSRPObject(t, 1),
		testLSPObject(t, 42, true, ""),
	)
	if _, err := manager.ProcessFrame("session-2", update); err == nil {
		t.Fatal("cross-session PCUpd must be blocked")
	} else {
		assertPCErrCode(t, err, ErrorTypeInvalidOperation)
	}

	report := testFrame(t, MsgPCRpt, testLSPObject(t, 42, true, ""))
	if _, err := manager.ProcessFrame("session-2", report); err == nil {
		t.Fatal("cross-session PCRpt must not steal delegation")
	} else {
		assertPCErrCode(t, err, ErrorTypeInvalidOperation)
	}
}

func TestPCInitiateLifecycleAndConflicts(t *testing.T) {
	manager := NewManager()
	if err := manager.AddSession("session-i", "tenant-a", "pcc-a"); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.ProcessFrame("session-i",
		testFrame(t, MsgOpen, testOpenObject(t, CapabilityFlagU|CapabilityFlagI))); err != nil {
		t.Fatal(err)
	}

	initGreen := testFrame(t, MsgPCInitiate,
		testSRPObject(t, 9),
		testLSPObject(t, 0, false, "green"),
	)
	if _, err := manager.ProcessFrame("session-i", initGreen); err != nil {
		t.Fatalf("PCInitiate failed: %v", err)
	}
	if pending := manager.PendingSRPIDs("session-i"); len(pending) != 1 || pending[0] != 9 {
		t.Fatalf("pending SRP = %v, want [9]", pending)
	}

	if _, err := manager.ProcessFrame("session-i", testFrame(t, MsgPCInitiate,
		testSRPObject(t, 10),
		testLSPObject(t, 0, false, "green"))); err == nil {
		t.Fatal("duplicate SYMBOLIC-PATH-NAME must be rejected")
	} else {
		assertPCErrCode(t, err, ErrorTypeBadParameterValue)
	}

	if _, err := manager.ProcessFrame("session-i", testFrame(t, MsgPCInitiate,
		testSRPObject(t, 9),
		testLSPObject(t, 0, false, "amber"))); err == nil {
		t.Fatal("replayed unclosed SRP-ID must be rejected")
	} else {
		assertPCErrCode(t, err, ErrorTypeInvalidOperation)
	}

	if _, err := manager.ProcessFrame("session-i", testFrame(t, MsgPCInitiate,
		testSRPObject(t, 11),
		testLSPObject(t, 0, false, ""))); err == nil {
		t.Fatal("PCInitiate without SYMBOLIC-PATH-NAME must be rejected")
	} else {
		assertPCErrCode(t, err, ErrorTypeMandatoryObjectMissing)
	}

	report := testFrame(t, MsgPCRpt,
		testSRPObject(t, 9),
		testLSPObject(t, 50, true, "green"),
	)
	if _, err := manager.ProcessFrame("session-i", report); err != nil {
		t.Fatalf("PCRpt for PCE-initiated LSP failed: %v", err)
	}
	record, ok := manager.LookupLSP("tenant-a", "pcc-a", 50)
	if !ok || !record.PCEInitiated || !record.Delegated || record.SymbolicPathName != "green" {
		t.Fatalf("unexpected initiated LSP record: %+v", record)
	}
	if _, err := manager.ProcessFrame("session-i", testFrame(t, MsgPCUpd,
		testSRPObject(t, 12),
		testLSPObject(t, 50, true, "green"),
	)); err != nil {
		t.Fatalf("update of delegated PCE-initiated LSP failed: %v", err)
	}
}

func TestPCInitiateRejectsExistingPLSPID(t *testing.T) {
	manager := NewManager()
	if err := manager.AddSession("session-i", "tenant-a", "pcc-a"); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.ProcessFrame("session-i",
		testFrame(t, MsgOpen, testOpenObject(t, CapabilityFlagI))); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.ProcessFrame("session-i",
		testFrame(t, MsgPCRpt, testLSPObject(t, 42, false, ""))); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.ProcessFrame("session-i", testFrame(t, MsgPCInitiate,
		testSRPObject(t, 1),
		testLSPObject(t, 42, false, "conflict"))); err == nil {
		t.Fatal("PCInitiate must not reuse an existing PLSP-ID")
	} else {
		assertPCErrCode(t, err, ErrorTypeInvalidOperation)
	}
}

func TestStatefulCapabilityIsEnforced(t *testing.T) {
	manager := NewManager()
	if err := manager.AddSession("session-1", "tenant-a", "pcc-a"); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.ProcessFrame("session-1",
		testFrame(t, MsgOpen, testOpenObject(t, 0))); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.ProcessFrame("session-1",
		testFrame(t, MsgPCRpt, testLSPObject(t, 42, true, ""))); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.ProcessFrame("session-1", testFrame(t, MsgPCUpd,
		testSRPObject(t, 1),
		testLSPObject(t, 42, true, ""))); err == nil {
		t.Fatal("PCUpd without U capability must be rejected")
	} else {
		assertPCErrCode(t, err, ErrorTypeInvalidOperation)
	}
}
