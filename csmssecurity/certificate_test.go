package csmssecurity

import (
	"crypto/ed25519"
	"crypto/rand"
	"crypto/x509"
	"crypto/x509/pkix"
	"errors"
	"testing"
	"time"
)

func TestCertificateAuthorityIssuesClientAuthCertificate(t *testing.T) {
	now := time.Date(2026, 12, 4, 12, 0, 0, 0, time.UTC)
	root, rootKey := makeRootCA(t, now.Add(-time.Hour), now.Add(48*time.Hour))
	ca, err := NewCertificateAuthorityWithClock(root, rootKey, func() time.Time { return now })
	if err != nil {
		t.Fatal(err)
	}
	_, deviceKey, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	csr := makeCSR(t, "CP-001", deviceKey)

	issued, err := ca.IssueCSR(csr, "CP-001", 24*time.Hour)
	if err != nil {
		t.Fatal(err)
	}
	if issued.Certificate.Subject.CommonName != "CP-001" {
		t.Fatalf("issued CN = %q", issued.Certificate.Subject.CommonName)
	}
	if issued.Certificate.IsCA {
		t.Fatal("device certificate was issued as a CA")
	}
	if len(issued.Certificate.ExtKeyUsage) != 1 || issued.Certificate.ExtKeyUsage[0] != x509.ExtKeyUsageClientAuth {
		t.Fatalf("unexpected extended key usage: %v", issued.Certificate.ExtKeyUsage)
	}
	if _, err := ValidateDeviceCertificate(issued.DER, ca.RootPool(), "CP-001", now); err != nil {
		t.Fatalf("issued certificate did not validate: %v", err)
	}
	if _, err := ValidateDeviceCertificate(issued.DER, ca.RootPool(), "CP-002", now); !errors.Is(err, ErrClientCertificate) {
		t.Fatalf("identity mismatch error = %v, want ErrClientCertificate", err)
	}
}

func TestCertificateAuthorityRejectsBadCSR(t *testing.T) {
	now := time.Date(2026, 12, 4, 12, 0, 0, 0, time.UTC)
	root, rootKey := makeRootCA(t, now.Add(-time.Hour), now.Add(48*time.Hour))
	ca, err := NewCertificateAuthorityWithClock(root, rootKey, func() time.Time { return now })
	if err != nil {
		t.Fatal(err)
	}
	_, deviceKey, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}

	badCN := makeCSR(t, "CP-OTHER", deviceKey)
	if _, err := ca.IssueCSR(badCN, "CP-001", time.Hour); !errors.Is(err, ErrCertificateIssuance) {
		t.Fatalf("CN mismatch error = %v, want ErrCertificateIssuance", err)
	}

	conflictingSAN, err := x509.CreateCertificateRequest(rand.Reader, &x509.CertificateRequest{
		Subject:  pkix.Name{CommonName: "CP-001"},
		DNSNames: []string{"CP-OTHER"},
	}, deviceKey)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := ca.IssueCSR(conflictingSAN, "CP-001", time.Hour); !errors.Is(err, ErrCertificateIssuance) {
		t.Fatalf("SAN mismatch error = %v, want ErrCertificateIssuance", err)
	}

	badSignature := makeCSR(t, "CP-001", deviceKey)
	badSignature[len(badSignature)-1] ^= 0xff
	if _, err := ca.IssueCSR(badSignature, "CP-001", time.Hour); !errors.Is(err, ErrCertificateIssuance) {
		t.Fatalf("bad CSR signature error = %v, want ErrCertificateIssuance", err)
	}

	if _, err := ca.IssueCSR([]byte("not a CSR"), "CP-001", time.Hour); !errors.Is(err, ErrCertificateIssuance) {
		t.Fatalf("malformed CSR error = %v, want ErrCertificateIssuance", err)
	}
}

func TestCertificateLifecycleAndRotation(t *testing.T) {
	now := time.Date(2026, 12, 4, 12, 0, 0, 0, time.UTC)
	root, rootKey := makeRootCA(t, now.Add(-time.Hour), now.Add(72*time.Hour))
	ca, err := NewCertificateAuthorityWithClock(root, rootKey, func() time.Time { return now })
	if err != nil {
		t.Fatal(err)
	}
	manager, err := NewCertificateManagerWithConfig(ca, CertificateManagerConfig{
		Validity:     48 * time.Hour,
		ChallengeTTL: 5 * time.Minute,
		Now:          func() time.Time { return now },
	})
	if err != nil {
		t.Fatal(err)
	}

	_, oldPrivate, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	issued, err := manager.Issue("CP-001", makeCSR(t, "CP-001", oldPrivate))
	if err != nil {
		t.Fatal(err)
	}
	if issued.Status.State != CertificateStateIssued {
		t.Fatalf("issue state = %s", issued.Status.State)
	}
	oldDER := issued.DER
	if _, err := manager.Activate("CP-001"); err != nil {
		t.Fatal(err)
	}
	status := manager.Status("CP-001")
	if status.State != CertificateStateActive || status.ActiveSerial == "" {
		t.Fatalf("unexpected active status: %+v", status)
	}
	oldSerial := status.ActiveSerial

	newPublic, newPrivate, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	newCSR := makeCSR(t, "CP-001", newPrivate)
	challenge, err := manager.RotationChallenge("CP-001")
	if err != nil {
		t.Fatal(err)
	}
	newPublicDER, err := x509.MarshalPKIXPublicKey(newPublic)
	if err != nil {
		t.Fatal(err)
	}
	message, err := CertificateRotationProofMessage("CP-001", oldSerial, newPublicDER, challenge)
	if err != nil {
		t.Fatal(err)
	}
	proof := ed25519.Sign(oldPrivate, message)

	rotation, err := manager.BeginRotation("CP-001", challenge, newCSR, proof)
	if err != nil {
		t.Fatal(err)
	}
	if rotation.Status.State != CertificateStateRotationPending || rotation.Status.PendingSerial == "" {
		t.Fatalf("unexpected rotation status: %+v", rotation.Status)
	}
	if rotation.Status.ActiveSerial != oldSerial {
		t.Fatalf("active serial changed before completion: %+v", rotation.Status)
	}

	completed, err := manager.CompleteRotation("CP-001")
	if err != nil {
		t.Fatal(err)
	}
	if completed.State != CertificateStateActive || completed.PendingSerial != "" || completed.ActiveSerial != serialString(rotation.Certificate) {
		t.Fatalf("unexpected completed status: %+v", completed)
	}
	if completed.ActiveSerial == oldSerial {
		t.Fatal("active serial did not rotate")
	}
	if _, err := manager.VerifyActiveCertificate("CP-001", oldDER); !errors.Is(err, ErrCertificateState) {
		t.Fatalf("superseded certificate error = %v, want ErrCertificateState", err)
	}
	if _, err := manager.VerifyActiveCertificate("CP-001", rotation.DER); err != nil {
		t.Fatalf("new active certificate was rejected: %v", err)
	}
}

func TestCertificateRotationRejectsInvalidProofAndKeepsState(t *testing.T) {
	now := time.Date(2026, 12, 4, 12, 0, 0, 0, time.UTC)
	root, rootKey := makeRootCA(t, now.Add(-time.Hour), now.Add(72*time.Hour))
	ca, err := NewCertificateAuthorityWithClock(root, rootKey, func() time.Time { return now })
	if err != nil {
		t.Fatal(err)
	}
	manager, err := NewCertificateManagerWithConfig(ca, CertificateManagerConfig{
		Validity:     48 * time.Hour,
		ChallengeTTL: 5 * time.Minute,
		Now:          func() time.Time { return now },
	})
	if err != nil {
		t.Fatal(err)
	}
	_, oldPrivate, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := manager.Issue("CP-001", makeCSR(t, "CP-001", oldPrivate)); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.Activate("CP-001"); err != nil {
		t.Fatal(err)
	}
	oldSerial := manager.Status("CP-001").ActiveSerial

	_, attackerPrivate, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	_, replacementPrivate, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	replacementCSR := makeCSR(t, "CP-001", replacementPrivate)
	replacementPublic := replacementPrivate.Public().(ed25519.PublicKey)
	replacementDER, err := x509.MarshalPKIXPublicKey(replacementPublic)
	if err != nil {
		t.Fatal(err)
	}

	challenge, err := manager.RotationChallenge("CP-001")
	if err != nil {
		t.Fatal(err)
	}
	message, err := CertificateRotationProofMessage("CP-001", oldSerial, replacementDER, challenge)
	if err != nil {
		t.Fatal(err)
	}
	badProof := ed25519.Sign(attackerPrivate, message)
	if _, err := manager.BeginRotation("CP-001", challenge, replacementCSR, badProof); !errors.Is(err, ErrRotationProof) {
		t.Fatalf("bad proof error = %v, want ErrRotationProof", err)
	}
	if manager.Status("CP-001").State != CertificateStateActive {
		t.Fatal("failed rotation changed the active state")
	}

	correctProof := ed25519.Sign(oldPrivate, message)
	if _, err := manager.BeginRotation("CP-001", []byte("wrong-challenge-value"), replacementCSR, correctProof); !errors.Is(err, ErrRotationProof) {
		t.Fatalf("challenge mismatch error = %v, want ErrRotationProof", err)
	}
	if _, err := manager.BeginRotation("CP-001", challenge, replacementCSR, correctProof); err != nil {
		t.Fatalf("retry with retained valid challenge failed: %v", err)
	}
}

func TestCertificateStateMachineRejectsIllegalTransitions(t *testing.T) {
	legal := []struct {
		from  CertificateState
		event CertificateEvent
		to    CertificateState
	}{
		{CertificateStateUnprovisioned, CertificateEventIssue, CertificateStateIssued},
		{CertificateStateIssued, CertificateEventActivate, CertificateStateActive},
		{CertificateStateActive, CertificateEventBeginRotation, CertificateStateRotationPending},
		{CertificateStateRotationPending, CertificateEventCompleteRotation, CertificateStateActive},
		{CertificateStateRotationPending, CertificateEventCancelRotation, CertificateStateActive},
		{CertificateStateActive, CertificateEventRevoke, CertificateStateRevoked},
		{CertificateStateRotationPending, CertificateEventRevoke, CertificateStateRevoked},
	}
	for _, test := range legal {
		to, ok := NextCertificateState(test.from, test.event)
		if !ok || to != test.to {
			t.Fatalf("%s + %s = %s,%v, want %s,true", test.from, test.event, to, ok, test.to)
		}
	}

	illegal := []struct {
		from  CertificateState
		event CertificateEvent
	}{
		{CertificateStateUnprovisioned, CertificateEventActivate},
		{CertificateStateIssued, CertificateEventBeginRotation},
		{CertificateStateActive, CertificateEventActivate},
		{CertificateStateActive, CertificateEventCompleteRotation},
		{CertificateStateRotationPending, CertificateEventIssue},
		{CertificateStateRevoked, CertificateEventIssue},
		{CertificateStateRevoked, CertificateEventActivate},
		{CertificateStateRevoked, CertificateEventRevoke},
	}
	for _, test := range illegal {
		if _, ok := NextCertificateState(test.from, test.event); ok {
			t.Fatalf("illegal transition %s + %s was accepted", test.from, test.event)
		}
	}
}

func TestCertificateManagerRejectsRepeatedIssueAndRevokedReactivation(t *testing.T) {
	now := time.Date(2026, 12, 4, 12, 0, 0, 0, time.UTC)
	root, rootKey := makeRootCA(t, now.Add(-time.Hour), now.Add(72*time.Hour))
	ca, err := NewCertificateAuthorityWithClock(root, rootKey, func() time.Time { return now })
	if err != nil {
		t.Fatal(err)
	}
	manager, err := NewCertificateManagerWithConfig(ca, CertificateManagerConfig{
		Validity: 48 * time.Hour,
		Now:      func() time.Time { return now },
	})
	if err != nil {
		t.Fatal(err)
	}
	_, firstKey, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := manager.Issue("CP-001", makeCSR(t, "CP-001", firstKey)); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.Issue("CP-001", makeCSR(t, "CP-001", firstKey)); !errors.Is(err, ErrCertificateState) {
		t.Fatalf("second issue error = %v, want ErrCertificateState", err)
	}
	if _, err := manager.Activate("CP-001"); err != nil {
		t.Fatal(err)
	}
	if _, err := manager.Revoke("CP-001"); err != nil {
		t.Fatal(err)
	}
	if manager.Status("CP-001").State != CertificateStateRevoked {
		t.Fatal("revocation did not reach terminal state")
	}
	if _, err := manager.Activate("CP-001"); !errors.Is(err, ErrCertificateState) {
		t.Fatalf("reactivation error = %v, want ErrCertificateState", err)
	}
}

func TestCertificateManagerRejectsExpiredActivation(t *testing.T) {
	base := time.Date(2026, 12, 4, 12, 0, 0, 0, time.UTC)
	root, rootKey := makeRootCA(t, base.Add(-time.Hour), base.Add(72*time.Hour))
	ca, err := NewCertificateAuthorityWithClock(root, rootKey, func() time.Time { return base })
	if err != nil {
		t.Fatal(err)
	}
	current := base
	manager, err := NewCertificateManagerWithConfig(ca, CertificateManagerConfig{
		Validity: time.Hour,
		Now:      func() time.Time { return current },
	})
	if err != nil {
		t.Fatal(err)
	}
	_, privateKey, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := manager.Issue("CP-001", makeCSR(t, "CP-001", privateKey)); err != nil {
		t.Fatal(err)
	}

	current = base.Add(2 * time.Hour)
	if _, err := manager.Activate("CP-001"); !errors.Is(err, ErrCertificateExpired) {
		t.Fatalf("expired activation error = %v, want ErrCertificateExpired", err)
	}
	if manager.Status("CP-001").State != CertificateStateIssued {
		t.Fatal("failed expired activation changed state")
	}
}
