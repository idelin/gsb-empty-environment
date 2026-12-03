package dane_test

import (
	"bytes"
	"context"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"errors"
	"fmt"
	"testing"

	dane "formal.local/w04-f7a0b3d236"
)

// TestUsageSelectorMatchingMatrix exercises every RFC 6698 policy
// combination: 4 usages x 2 selectors x 3 matching types = 24 bindings,
// each pinned to the certificate target that the usage mandates.
func TestUsageSelectorMatchingMatrix(t *testing.T) {
	usages := []dane.Usage{
		dane.UsagePKIXTA,
		dane.UsagePKIXEE,
		dane.UsageDANETA,
		dane.UsageDANEEE,
	}
	selectors := []dane.Selector{dane.SelectorCertificate, dane.SelectorSPKI}
	matchingTypes := []dane.MatchingType{
		dane.MatchingExact,
		dane.MatchingSHA256,
		dane.MatchingSHA512,
	}

	for _, usage := range usages {
		for _, selector := range selectors {
			for _, matching := range matchingTypes {
				caseName := fmt.Sprintf("usage%d_%s_%s", usage, selector, matching)
				t.Run(caseName, func(t *testing.T) {
					pki := newGSBPKI(t, "matrix")

					var target *x509.Certificate
					chain := pki.chain()
					var roots *x509.CertPool
					var wantMethod dane.Method

					switch usage {
					case dane.UsageDANEEE:
						// RFC 6698 §2.1.1(3): target is the presented leaf.
						target = pki.leafCert
						wantMethod = dane.MethodDANEEE
					case dane.UsagePKIXEE:
						// Target is the leaf; PKIX path must also validate.
						target = pki.leafCert
						roots = pki.rootsPool()
						wantMethod = dane.MethodPKIXEE
					case dane.UsageDANETA:
						// Target is the intermediate CA that issues the leaf.
						target = pki.intCert
						wantMethod = dane.MethodDANETA
					case dane.UsagePKIXTA:
						// Target is the PKIX trust anchor (root).
						target = pki.rootCert
						roots = pki.rootsPool()
						wantMethod = dane.MethodPKIXTA
					}

					record := gsbTLSARecord(t, target, usage, selector, matching)
					recordSet := gsbSecureSet(pki.owner(), record)
					options := dane.Options{Roots: roots, ServerName: pki.serverName()}

					decision, err := dane.Authenticate(recordSet, chain, options)
					if err != nil {
						t.Fatalf("Authenticate(%s) unexpected error: %v", caseName, err)
					}
					if !decision.Authenticated {
						t.Fatalf("Authenticate(%s) returned unauthenticated decision", caseName)
					}
					if decision.Method != wantMethod {
						t.Fatalf("Authenticate(%s) method = %q, want %q", caseName, decision.Method, wantMethod)
					}
					binding := decision.DANE.Binding
					if binding.Record.Usage != usage || binding.Record.Selector != selector ||
						binding.Record.MatchingType != matching {
						t.Fatalf("matched binding record mismatch: %+v", binding.Record)
					}
					if binding.Target == nil || !bytes.Equal(binding.Target.Raw, target.Raw) {
						t.Fatalf("binding target is not the expected certificate")
					}
					if usage == dane.UsagePKIXEE || usage == dane.UsagePKIXTA {
						if !binding.PKIXVerified {
							t.Fatalf("usage %s must record PKIX verification", usage)
						}
					}
					if usage == dane.UsageDANETA && binding.Anchor == nil {
						t.Fatalf("DANE-TA binding must carry the pinned anchor")
					}
				})
			}
		}
	}
}

// TestDANETAExactRootOmittedFromChain verifies the RFC 7671 truncated-chain
// case: an exact full-certificate DANE-TA record carries the root itself,
// while the server only sends leaf + intermediate. The association
// certificate is reconstructed and used as the anchor.
func TestDANETAExactRootOmittedFromChain(t *testing.T) {
	pki := newGSBPKI(t, "truncated")
	record := gsbTLSARecord(t, pki.rootCert, dane.UsageDANETA, dane.SelectorCertificate, dane.MatchingExact)
	recordSet := gsbSecureSet(pki.owner(), record)

	result, err := dane.Verify(recordSet, pki.chainWithoutRoot(), dane.Options{ServerName: pki.serverName()})
	if err != nil {
		t.Fatalf("Verify with omitted root failed: %v", err)
	}
	binding := result.Binding
	if binding.Method != dane.MethodDANETA {
		t.Fatalf("method = %q, want DANE-TA", binding.Method)
	}
	if binding.ChainIndex != -1 {
		t.Fatalf("chain index = %d, want -1 (reconstructed anchor)", binding.ChainIndex)
	}
	if !bytes.Equal(binding.Anchor.Raw, pki.rootCert.Raw) {
		t.Fatalf("anchor is not the pinned root")
	}
}

// TestDANETADigestSPKIRootWithFullChain covers a digest SPKI pin of the root
// when the root is present in the presented chain.
func TestDANETADigestSPKIRootWithFullChain(t *testing.T) {
	pki := newGSBPKI(t, "rootpin")
	record := gsbTLSARecord(t, pki.rootCert, dane.UsageDANETA, dane.SelectorSPKI, dane.MatchingSHA256)
	recordSet := gsbSecureSet(pki.owner(), record)

	decision, err := dane.Authenticate(recordSet, pki.chain(), dane.Options{ServerName: pki.serverName()})
	if err != nil {
		t.Fatalf("Authenticate failed: %v", err)
	}
	if decision.Method != dane.MethodDANETA || decision.DANE.Binding.ChainIndex != 2 {
		t.Fatalf("unexpected decision: %+v", decision)
	}
}

// TestRecordOrderAndUnusableRecords ensures a later valid record can win and
// that unsupported records are ignored rather than poisoning the set.
func TestRecordOrderAndUnusableRecords(t *testing.T) {
	pki := newGSBPKI(t, "order")

	wrongDigest := make([]byte, 32)
	for i := range wrongDigest {
		wrongDigest[i] = byte(i + 1)
	}
	first := dane.TLSA{Usage: dane.UsageDANEEE, Selector: dane.SelectorSPKI, MatchingType: dane.MatchingSHA256, Association: wrongDigest}
	unsupported := dane.TLSA{Usage: 255, Selector: 9, MatchingType: 7, Association: []byte("x")}
	valid := gsbTLSARecord(t, pki.leafCert, dane.UsageDANEEE, dane.SelectorCertificate, dane.MatchingSHA512)

	recordSet := gsbSecureSet(pki.owner(), first, unsupported, valid)
	decision, err := dane.Authenticate(recordSet, pki.chain(), dane.Options{})
	if err != nil {
		t.Fatalf("expected the valid later record to authenticate: %v", err)
	}
	if decision.Method != dane.MethodDANEEE {
		t.Fatalf("method = %q, want DANE-EE", decision.Method)
	}
}

// TestSelectorPrecision verifies that a digest computed over the full
// certificate is NOT accepted for a Selector=SPKI record (and vice versa),
// proving the Selector field drives the exact bytes hashed.
func TestSelectorPrecision(t *testing.T) {
	pki := newGSBPKI(t, "selector")

	certDigest := sha256.Sum256(pki.leafCert.Raw)
	wrongSelectorRecord := dane.TLSA{
		Usage:        dane.UsageDANEEE,
		Selector:     dane.SelectorSPKI, // claims SPKI...
		MatchingType: dane.MatchingSHA256,
		Association:  certDigest[:], // ...but digest is over the full cert
	}
	recordSet := gsbSecureSet(pki.owner(), wrongSelectorRecord)
	_, err := dane.Verify(recordSet, pki.chain(), dane.Options{})
	if !errors.Is(err, dane.ErrNoAssociationMatch) {
		t.Fatalf("expected ErrNoAssociationMatch for selector mismatch, got %v", err)
	}

	spkiDigest := sha256.Sum256(pki.leafCert.RawSubjectPublicKeyInfo)
	correct := dane.TLSA{
		Usage:        dane.UsageDANEEE,
		Selector:     dane.SelectorSPKI,
		MatchingType: dane.MatchingSHA256,
		Association:  spkiDigest[:],
	}
	if _, err := dane.Verify(gsbSecureSet(pki.owner(), correct), pki.chain(), dane.Options{}); err != nil {
		t.Fatalf("SPKI digest record should match: %v", err)
	}
}

// TestTamperedAssociationRejected checks that flipping association bytes
// produces a hard mismatch for every matching type.
func TestTamperedAssociationRejected(t *testing.T) {
	for _, matching := range []dane.MatchingType{dane.MatchingExact, dane.MatchingSHA256, dane.MatchingSHA512} {
		t.Run(fmt.Sprintf("matching-%d", matching), func(t *testing.T) {
			pki := newGSBPKI(t, "tamper")
			record := gsbTLSARecord(t, pki.leafCert, dane.UsageDANEEE, dane.SelectorCertificate, matching)
			if len(record.Association) == 0 {
				t.Fatal("empty association")
			}
			record.Association[0] ^= 0xFF
			recordSet := gsbSecureSet(pki.owner(), record)
			_, err := dane.Verify(recordSet, pki.chain(), dane.Options{})
			if !errors.Is(err, dane.ErrNoAssociationMatch) {
				t.Fatalf("expected ErrNoAssociationMatch after tamper, got %v", err)
			}
		})
	}
}

// TestDNSSECGateMandatory proves DNSSEC validation is a hard prerequisite:
// an unvalidated RRset is rejected even when its association would match the
// chain exactly, and Authenticate fails closed instead of using the data.
func TestDNSSECGateMandatory(t *testing.T) {
	pki := newGSBPKI(t, "dnssec")
	record := gsbTLSARecord(t, pki.leafCert, dane.UsageDANEEE, dane.SelectorCertificate, dane.MatchingExact)
	unsecure := &dane.RecordSet{Owner: pki.owner(), Records: []dane.TLSA{record}, DNSSECSecure: false}

	_, err := dane.Verify(unsecure, pki.chain(), dane.Options{})
	if !errors.Is(err, dane.ErrDNSSECNotValidated) {
		t.Fatalf("Verify expected ErrDNSSECNotValidated, got %v", err)
	}

	decision, err := dane.Authenticate(unsecure, pki.chain(), dane.Options{Roots: pki.rootsPool()})
	if !errors.Is(err, dane.ErrDNSSECNotValidated) {
		t.Fatalf("Authenticate expected ErrDNSSECNotValidated, got %v", err)
	}
	if decision != nil {
		t.Fatalf("Authenticate must return nil decision on DNSSEC failure, got %+v", decision)
	}
}

// TestNoUsableRecordsAllowsPKIXPerRFC handles the RFC 6698 "zero usable
// certificate associations" case: a secure RRset whose records are all
// malformed/unknown carries no usable binding, so the handshake layer may
// use ordinary PKIX validation.
func TestNoUsableRecordsAllowsPKIXPerRFC(t *testing.T) {
	pki := newGSBPKI(t, "nousable")
	invalid := []dane.TLSA{
		{Usage: 255, Selector: 0, MatchingType: 0, Association: []byte("x")},
		{Usage: dane.UsageDANEEE, Selector: dane.SelectorSPKI, MatchingType: dane.MatchingSHA256, Association: []byte("too-short")},
	}
	recordSet := gsbSecureSet(pki.owner(), invalid...)

	if usable := recordSet.UsableRecords(); len(usable) != 0 {
		t.Fatalf("expected no usable records, got %d", len(usable))
	}
	if _, err := dane.Verify(recordSet, pki.chain(), dane.Options{}); !errors.Is(err, dane.ErrNoUsableRecords) {
		t.Fatalf("Verify expected ErrNoUsableRecords, got %v", err)
	}

	decision, err := dane.Authenticate(recordSet, pki.chain(), dane.Options{
		Roots:      pki.rootsPool(),
		ServerName: pki.serverName(),
	})
	if err != nil {
		t.Fatalf("zero-usable set should fall back to PKIX, got error: %v", err)
	}
	if !decision.UsedPKIXFallback || decision.Method != dane.MethodPKIX {
		t.Fatalf("expected PKIX fallback decision, got %+v", decision)
	}
}

// TestAuthenticateNoRecordSetUsesPKIX is the baseline no-DANE path.
func TestAuthenticateNoRecordSetUsesPKIX(t *testing.T) {
	pki := newGSBPKI(t, "nodane")
	decision, err := dane.Authenticate(nil, pki.chain(), dane.Options{
		Roots:      pki.rootsPool(),
		ServerName: pki.serverName(),
	})
	if err != nil {
		t.Fatalf("nil RecordSet with valid chain should pass PKIX: %v", err)
	}
	if decision.Method != dane.MethodPKIX || !decision.UsedPKIXFallback {
		t.Fatalf("unexpected decision: %+v", decision)
	}

	if _, err := dane.Authenticate(nil, pki.chain(), dane.Options{ServerName: "wrong.example"}); err == nil {
		t.Fatal("PKIX name mismatch must fail")
	}
}

// TestAntiDowngradePinnedBindingBlocksWeakPKIXAnchor is the central
// anti-downgrade scenario: the zone publishes a DNSSEC-secure TLSA binding
// for the legitimate key, but the server presents a different certificate
// that is perfectly valid under the client's ordinary trust store (a weak /
// alternate CA anchor). Ordinary PKIX would accept it; DANE must reject and
// must not fall back.
func TestAntiDowngradePinnedBindingBlocksWeakPKIXAnchor(t *testing.T) {
	pinned := newGSBPKI(t, "victim")
	rogue := newGSBPKI(t, "victim") // same DNS identity, independent keys/CA
	owner := pinned.owner()
	serverName := pinned.serverName()

	// Baseline: the rogue chain is valid under the "ordinary" trust anchor
	// pool that contains the rogue CA. This is exactly the weak-anchor
	// acceptance the downgrade would rely on.
	baselineChains, err := dane.PKIXVerify(rogue.chain(), dane.Options{
		Roots:      rogue.rootsPool(),
		ServerName: serverName,
	})
	if err != nil || len(baselineChains) == 0 {
		t.Fatalf("precondition failed: rogue chain should pass ordinary PKIX, err=%v chains=%d", err, len(baselineChains))
	}

	// Scenario 1: DANE-EE(3) SHA-256/SPKI pin of the legitimate leaf key.
	pinnedEE := gsbSecureSet(owner, gsbTLSARecord(t, pinned.leafCert,
		dane.UsageDANEEE, dane.SelectorSPKI, dane.MatchingSHA256))
	decision, err := dane.Authenticate(pinnedEE, rogue.chain(), dane.Options{
		Roots:      rogue.rootsPool(), // ordinary store trusts the rogue CA
		ServerName: serverName,
	})
	if err == nil {
		t.Fatalf("DANE-EE pin must reject the rogue chain, decision=%+v", decision)
	}
	if decision != nil {
		t.Fatalf("failed DANE decision must be nil, got %+v", decision)
	}
	if !errors.Is(err, dane.ErrDowngradeBlocked) {
		t.Fatalf("error must wrap ErrDowngradeBlocked, got %v", err)
	}
	if !errors.Is(err, dane.ErrNoAssociationMatch) {
		t.Fatalf("error must wrap ErrNoAssociationMatch, got %v", err)
	}

	// Scenario 2: DANE-TA(2) pin of the legitimate root; the rogue chain
	// chains to a different CA and must not be accepted via the PKIX store.
	pinnedTA := gsbSecureSet(owner, gsbTLSARecord(t, pinned.rootCert,
		dane.UsageDANETA, dane.SelectorCertificate, dane.MatchingSHA512))
	_, err = dane.Authenticate(pinnedTA, rogue.chain(), dane.Options{
		Roots:      rogue.rootsPool(),
		ServerName: serverName,
	})
	if !errors.Is(err, dane.ErrDowngradeBlocked) || !errors.Is(err, dane.ErrNoAssociationMatch) {
		t.Fatalf("DANE-TA mismatch must hard-fail with downgrade block, got %v", err)
	}

	// Scenario 3: PKIX-EE(1) pin of the legitimate leaf even when the
	// client trust store contains the rogue anchor. The TLSA association
	// does not match the rogue leaf, so no PKIX-only rescue is possible.
	pinnedPKIXEE := gsbSecureSet(owner, gsbTLSARecord(t, pinned.leafCert,
		dane.UsagePKIXEE, dane.SelectorCertificate, dane.MatchingExact))
	_, err = dane.Authenticate(pinnedPKIXEE, rogue.chain(), dane.Options{
		Roots:      rogue.rootsPool(),
		ServerName: serverName,
	})
	if !errors.Is(err, dane.ErrDowngradeBlocked) {
		t.Fatalf("PKIX-EE pin mismatch must block fallback, got %v", err)
	}

	// Control: the SAME pinned record + the legitimate chain authenticates.
	control, err := dane.Authenticate(pinnedEE, pinned.chain(), dane.Options{
		Roots:      pinned.rootsPool(),
		ServerName: serverName,
	})
	if err != nil {
		t.Fatalf("control case with legitimate chain should pass: %v", err)
	}
	if control.Method != dane.MethodDANEEE {
		t.Fatalf("control method = %q, want DANE-EE", control.Method)
	}
}

// TestAntiDowngradeUnvalidatedInjectedBinding ensures an attacker-controlled
// TLSA-like set that lacks DNSSEC validation (for example injected through a
// tampered DNS path) can never be used to authenticate the rogue chain.
func TestAntiDowngradeUnvalidatedInjectedBinding(t *testing.T) {
	pinned := newGSBPKI(t, "inject")
	rogue := newGSBPKI(t, "inject")

	// Attacker publishes a record matching the rogue certificate but the
	// RRset has no DNSSEC secure state.
	injected := &dane.RecordSet{
		Owner:        pinned.owner(),
		DNSSECSecure: false,
		Records: []dane.TLSA{gsbTLSARecord(t, rogue.leafCert,
			dane.UsageDANEEE, dane.SelectorCertificate, dane.MatchingExact)},
	}
	decision, err := dane.Authenticate(injected, rogue.chain(), dane.Options{
		Roots:      rogue.rootsPool(),
		ServerName: pinned.serverName(),
	})
	if !errors.Is(err, dane.ErrDNSSECNotValidated) {
		t.Fatalf("injected unvalidated binding must be rejected, got %v", err)
	}
	if decision != nil {
		t.Fatalf("no decision may be returned for unvalidated binding: %+v", decision)
	}
}

// TestFetchAndAuthenticateFlow exercises the fetcher -> Authenticate path
// with an in-memory fetcher, including owner-name propagation and errors.
func TestFetchAndAuthenticateFlow(t *testing.T) {
	pki := newGSBPKI(t, "fetch")
	recordSet := gsbSecureSet(pki.owner(), gsbTLSARecord(t, pki.leafCert,
		dane.UsageDANEEE, dane.SelectorSPKI, dane.MatchingSHA256))
	fetcher := &gsbFakeFetcher{recordSet: recordSet}

	decision, err := dane.FetchAndAuthenticate(context.Background(), fetcher, pki.owner(),
		pki.chain(), dane.Options{})
	if err != nil {
		t.Fatalf("FetchAndAuthenticate failed: %v", err)
	}
	if decision.Method != dane.MethodDANEEE {
		t.Fatalf("method = %q, want DANE-EE", decision.Method)
	}
	if fetcher.calls != 1 || fetcher.ownerSeen != pki.owner() {
		t.Fatalf("fetcher calls=%d owner=%q, want one call with %q", fetcher.calls, fetcher.ownerSeen, pki.owner())
	}

	failing := &gsbFakeFetcher{err: errors.New("dns timeout")}
	if _, err := dane.FetchAndAuthenticate(context.Background(), failing, pki.owner(), pki.chain(), dane.Options{}); err == nil {
		t.Fatal("fetcher error must propagate")
	}
}

// TestVerifyTLSConnectionIntegration drives the handshake-layer adapter with
// a synthetic crypto/tls.ConnectionState.
func TestVerifyTLSConnectionIntegration(t *testing.T) {
	pki := newGSBPKI(t, "tlsconn")
	connectionState := tls.ConnectionState{
		ServerName:       pki.serverName(),
		PeerCertificates: pki.chain(),
	}

	// Usage PKIX-EE + inherited ServerName + explicit roots.
	recordSet := gsbSecureSet(pki.owner(), gsbTLSARecord(t, pki.leafCert,
		dane.UsagePKIXEE, dane.SelectorCertificate, dane.MatchingSHA256))
	decision, err := dane.VerifyTLSConnection(recordSet, connectionState, dane.Options{
		Roots: pki.rootsPool(),
	})
	if err != nil {
		t.Fatalf("VerifyTLSConnection valid case failed: %v", err)
	}
	if decision.Method != dane.MethodPKIXEE {
		t.Fatalf("method = %q, want PKIX-EE", decision.Method)
	}

	// Mismatched binding against the same connection state must abort.
	other := newGSBPKI(t, "tlsconn-other")
	mismatch := gsbSecureSet(pki.owner(), gsbTLSARecord(t, other.leafCert,
		dane.UsageDANEEE, dane.SelectorCertificate, dane.MatchingExact))
	if _, err := dane.VerifyTLSConnection(mismatch, connectionState, dane.Options{}); !errors.Is(err, dane.ErrDowngradeBlocked) {
		t.Fatalf("mismatched TLS connection must be blocked, got %v", err)
	}

	// The tls.Config.VerifyConnection callback builder wires the fetcher.
	fetcher := &gsbFakeFetcher{recordSet: recordSet}
	callback := dane.NewTLSVerifyConnection(fetcher, pki.owner(), dane.Options{Roots: pki.rootsPool()})
	if err := callback(connectionState); err != nil {
		t.Fatalf("VerifyConnection callback rejected valid state: %v", err)
	}

	badFetcher := &gsbFakeFetcher{recordSet: mismatch}
	badCallback := dane.NewTLSVerifyConnection(badFetcher, pki.owner(), dane.Options{})
	if err := badCallback(connectionState); err == nil {
		t.Fatal("VerifyConnection callback must reject mismatched TLSA")
	}
}

// TestVerifyRejectsMalformedInputs covers nil/empty inputs.
func TestVerifyRejectsMalformedInputs(t *testing.T) {
	pki := newGSBPKI(t, "inputs")
	if _, err := dane.Verify(nil, pki.chain(), dane.Options{}); !errors.Is(err, dane.ErrNilRecordSet) {
		t.Fatalf("nil RecordSet: got %v", err)
	}
	secure := gsbSecureSet(pki.owner(), gsbTLSARecord(t, pki.leafCert, dane.UsageDANEEE, dane.SelectorCertificate, dane.MatchingExact))
	if _, err := dane.Verify(secure, nil, dane.Options{}); !errors.Is(err, dane.ErrEmptyChain) {
		t.Fatalf("empty chain: got %v", err)
	}
	if _, err := dane.Authenticate(secure, []*x509.Certificate{nil}, dane.Options{}); !errors.Is(err, dane.ErrEmptyChain) {
		t.Fatalf("nil leaf: got %v", err)
	}
}
