package pac_test

import (
	"errors"
	"testing"

	"formal.local/w02-ac3c5e0d6f/pac"
)

func TestSID_ParseStringAndRoundTrip(t *testing.T) {
	raw := mustSIDBytes(t, sidWithRID(testDomainSID, 519))
	sid, err := pac.ParseSID(raw)
	if err != nil {
		t.Fatalf("ParseSID: %v", err)
	}
	wantString := "S-1-5-21-1000-2000-3000-519"
	if got := sid.String(); got != wantString {
		t.Fatalf("SID.String() = %q, want %q", got, wantString)
	}
	if sid.RID() != 519 {
		t.Fatalf("RID = %d, want 519", sid.RID())
	}
	if got := sid.DomainPrefix(); got != "S-1-5-21-1000-2000-3000" {
		t.Fatalf("DomainPrefix = %q", got)
	}
	if !sid.Equal(sidWithRID(testDomainSID, 519)) {
		t.Fatal("Equal failed for identical SIDs")
	}

	roundTrip, err := sid.MarshalBinary()
	if err != nil {
		t.Fatalf("MarshalBinary: %v", err)
	}
	if string(roundTrip) != string(raw) {
		t.Fatal("MarshalBinary round trip differs")
	}
}

func TestSID_ParseRejectsMalformed(t *testing.T) {
	if _, err := pac.ParseSID([]byte{1, 5, 0, 0, 0, 0, 0, 5, 1}); !errors.Is(err, pac.ErrSID) {
		t.Fatalf("short SID error = %v, want ErrSID", err)
	}
	badRevision := append([]byte(nil), mustSIDBytes(t, testDomainSID)...)
	badRevision[0] = 2
	if _, err := pac.ParseSID(badRevision); !errors.Is(err, pac.ErrSID) {
		t.Fatalf("bad revision error = %v, want ErrSID", err)
	}
	truncated := mustSIDBytes(t, testDomainSID)[:10]
	if _, err := pac.ParseSID(truncated); !errors.Is(err, pac.ErrSID) {
		t.Fatalf("truncated SID error = %v, want ErrSID", err)
	}
}

func TestSIDFilter_TrustedPrefixAllowsBenignGroup(t *testing.T) {
	filter := pac.DefaultSIDFilterPolicy().TrustDomain(testDomainSID)
	benign := sidWithRID(testForestRootSID, 1100) // forest root custom group, prefix explicitly trusted
	filter.TrustDomain(testForestRootSID)
	decision := filter.Check(benign, pac.SIDSourceExtra, 0)
	if !decision.Allowed {
		t.Fatalf("benign trusted SID %s rejected: %v", benign, decision.Reason)
	}
}

func TestSIDFilter_BlocksUntrustedPrefix(t *testing.T) {
	filter := pac.DefaultSIDFilterPolicy().TrustDomain(testDomainSID)
	attacker := sidWithRID(evilForestSID, 1100)
	decision := filter.Check(attacker, pac.SIDSourceExtra, 0)
	if decision.Allowed {
		t.Fatalf("untrusted SID %s allowed", attacker)
	}
	if !errors.Is(decision.Reason, pac.ErrUntrustedPrefix) {
		t.Fatalf("reason = %v, want ErrUntrustedPrefix", decision.Reason)
	}
}

// TestSIDFilter_BlocksRID519EvenFromTrustedPrefix proves the privileged-RID
// guard is independent of domain trust (defense in depth against cross-forest
// Enterprise Admins injection).
func TestSIDFilter_BlocksRID519EvenFromTrustedPrefix(t *testing.T) {
	filter := pac.DefaultSIDFilterPolicy().TrustDomain(testForestRootSID)
	enterpriseAdmins := sidWithRID(testForestRootSID, 519)
	decision := filter.Check(enterpriseAdmins, pac.SIDSourceExtra, 0)
	if decision.Allowed {
		t.Fatal("RID 519 Enterprise Admins must be blocked in ExtraSids by default")
	}
	if !errors.Is(decision.Reason, pac.ErrPrivilegedRID) {
		t.Fatalf("reason = %v, want ErrPrivilegedRID", decision.Reason)
	}

	domainAdmins := sidWithRID(testDomainSID, 512)
	filter.TrustDomain(testDomainSID)
	decision = filter.Check(domainAdmins, pac.SIDSourceResource, 0)
	if decision.Allowed || !errors.Is(decision.Reason, pac.ErrPrivilegedRID) {
		t.Fatalf("RID 512 in resource list: allowed=%v reason=%v", decision.Allowed, decision.Reason)
	}

	// Policy can opt out of the RID guard when the operator has verified the
	// cross-domain admin nesting; prefix trust still applies.
	strictOff := pac.DefaultSIDFilterPolicy()
	strictOff.BlockPrivilegedRIDs = false
	strictOff.TrustDomain(testForestRootSID)
	if d := strictOff.Check(enterpriseAdmins, pac.SIDSourceExtra, 0); !d.Allowed {
		t.Fatalf("policy with RID guard disabled should allow trusted 519, got %v", d.Reason)
	}
	if d := strictOff.Check(sidWithRID(evilForestSID, 519), pac.SIDSourceExtra, 0); d.Allowed {
		t.Fatal("untrusted prefix must still be blocked when RID guard is off")
	}
}
