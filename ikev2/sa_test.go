package ikev2_test

import (
	"errors"
	"net"
	"testing"

	"formal.local/w30-58556b4b3d/ikev2"
)

func weakSet(encr, prf, integ, dh, esn uint16) [][]byte {
	return [][]byte{
		transformBody(ikev2.TransformEncryption, encr, 128),
		transformBody(ikev2.TransformPRF, prf, 0),
		transformBody(ikev2.TransformInteg, integ, 0),
		transformBody(ikev2.TransformDH, dh, 0),
		transformBody(ikev2.TransformESN, esn, 0),
	}
}

// Weak transforms and truncation-based downgrade attempts are all rejected.
func TestWeakTransformDowngrade(t *testing.T) {
	src := net.ParseIP("198.51.100.10")
	cases := []struct {
		name       string
		transforms [][]byte
		want       error
	}{
		{"weak encryption DES", weakSet(ikev2.ENCR_DES, ikev2.PRF_HMAC_SHA2_256,
			ikev2.INTEG_HMAC_SHA2_256_128, ikev2.DH_MODP_2048, ikev2.ESNNoESN), ikev2.ErrWeakTransform},
		{"NULL encryption", weakSet(ikev2.ENCR_NULL, ikev2.PRF_HMAC_SHA2_256,
			ikev2.INTEG_HMAC_SHA2_256_128, ikev2.DH_MODP_2048, ikev2.ESNNoESN), ikev2.ErrWeakTransform},
		{"3DES encryption", weakSet(ikev2.ENCR_3DES, ikev2.PRF_HMAC_SHA2_256,
			ikev2.INTEG_HMAC_SHA2_256_128, ikev2.DH_MODP_2048, ikev2.ESNNoESN), ikev2.ErrWeakTransform},
		{"MD5 integrity", weakSet(ikev2.ENCR_AES_CBC, ikev2.PRF_HMAC_SHA2_256,
			ikev2.INTEG_HMAC_MD5_96, ikev2.DH_MODP_2048, ikev2.ESNNoESN), ikev2.ErrWeakTransform},
		{"SHA1 PRF", weakSet(ikev2.ENCR_AES_CBC, ikev2.PRF_HMAC_SHA1,
			ikev2.INTEG_HMAC_SHA2_256_128, ikev2.DH_MODP_2048, ikev2.ESNNoESN), ikev2.ErrWeakTransform},
		{"MODP-1024 DH", weakSet(ikev2.ENCR_AES_CBC, ikev2.PRF_HMAC_SHA2_256,
			ikev2.INTEG_HMAC_SHA2_256_128, ikev2.DH_MODP_1024, ikev2.ESNNoESN), ikev2.ErrWeakTransform},
		{"MODP-768 DH", weakSet(ikev2.ENCR_AES_CBC, ikev2.PRF_HMAC_SHA2_256,
			ikev2.INTEG_HMAC_SHA2_256_128, ikev2.DH_MODP_768, ikev2.ESNNoESN), ikev2.ErrWeakTransform},
		{"missing mandatory PRF", [][]byte{
			transformBody(ikev2.TransformEncryption, ikev2.ENCR_AES_CBC, 128),
			transformBody(ikev2.TransformInteg, ikev2.INTEG_HMAC_SHA2_256_128, 0),
			transformBody(ikev2.TransformDH, ikev2.DH_MODP_2048, 0),
			transformBody(ikev2.TransformESN, ikev2.ESNNoESN, 0),
		}, ikev2.ErrMissingTransform},
		{"duplicate transform type", append(strongTransforms(),
			transformBody(ikev2.TransformPRF, ikev2.PRF_HMAC_SHA2_384, 0)), ikev2.ErrDuplicateTransform},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			e := newTestEngine(t)
			initSPI := spi(5)
			_, cookieData := firstContact(t, e, initSPI, src)
			nonce, ok := ikev2.CookieNonce(cookieData)
			if !ok {
				t.Fatal("cookie nonce")
			}
			weakSA := saBody(proposalBody(1, ikev2.ProtocolIKE, tc.transforms...))
			req := buildInitRequest(initSPI, 0, retryPayloads(weakSA, nonce, cookieData))
			if _, err := e.HandlePacket(req, src); !errors.Is(err, tc.want) {
				t.Fatalf("expected %v, got %v", tc.want, err)
			}
			if got := e.StateOf(initSPI); got != ikev2.StateNone {
				t.Fatalf("weak negotiation must not create state, got %v", got)
			}
		})
	}
}

func TestAESKeyLengthAndCombinedMode(t *testing.T) {
	p := ikev2.DefaultPolicy()

	shortAES := saBody(proposalBody(1, ikev2.ProtocolIKE, weakSet(ikev2.ENCR_AES_CBC,
		ikev2.PRF_HMAC_SHA2_256, ikev2.INTEG_HMAC_SHA2_256_128, ikev2.DH_MODP_2048, ikev2.ESNNoESN)...))
	// Override key length to 64 bits via a dedicated builder.
	shortBody := saBody(proposalBody(1, ikev2.ProtocolIKE,
		transformBody(ikev2.TransformEncryption, ikev2.ENCR_AES_CBC, 64),
		transformBody(ikev2.TransformPRF, ikev2.PRF_HMAC_SHA2_256, 0),
		transformBody(ikev2.TransformInteg, ikev2.INTEG_HMAC_SHA2_256_128, 0),
		transformBody(ikev2.TransformDH, ikev2.DH_MODP_2048, 0),
		transformBody(ikev2.TransformESN, ikev2.ESNNoESN, 0),
	))
	_ = shortAES
	sa, err := ikev2.ParseSA(shortBody)
	if err != nil {
		t.Fatalf("parse: %v", err)
	}
	if err := p.CheckSA(sa); !errors.Is(err, ikev2.ErrWeakTransform) {
		t.Fatalf("64-bit AES key: expected ErrWeakTransform, got %v", err)
	}

	// GCM is combined mode: INTEG_NONE must be accepted.
	gcmBody := saBody(proposalBody(1, ikev2.ProtocolIKE,
		transformBody(ikev2.TransformEncryption, ikev2.ENCR_AES_GCM_ICV16, 128),
		transformBody(ikev2.TransformPRF, ikev2.PRF_HMAC_SHA2_256, 0),
		transformBody(ikev2.TransformInteg, ikev2.INTEG_NONE, 0),
		transformBody(ikev2.TransformDH, ikev2.DH_CURVE_25519, 0),
		transformBody(ikev2.TransformESN, ikev2.ESNNoESN, 0),
	))
	gcmSA, err := ikev2.ParseSA(gcmBody)
	if err != nil {
		t.Fatalf("parse gcm: %v", err)
	}
	if err := p.CheckSA(gcmSA); err != nil {
		t.Fatalf("GCM + INTEG_NONE should be allowed: %v", err)
	}

	// INTEG_NONE with ordinary CBC must fail.
	cbcNone := saBody(proposalBody(1, ikev2.ProtocolIKE,
		transformBody(ikev2.TransformEncryption, ikev2.ENCR_AES_CBC, 128),
		transformBody(ikev2.TransformPRF, ikev2.PRF_HMAC_SHA2_256, 0),
		transformBody(ikev2.TransformInteg, ikev2.INTEG_NONE, 0),
		transformBody(ikev2.TransformDH, ikev2.DH_MODP_2048, 0),
		transformBody(ikev2.TransformESN, ikev2.ESNNoESN, 0),
	))
	badSA, _ := ikev2.ParseSA(cbcNone)
	if err := p.CheckSA(badSA); !errors.Is(err, ikev2.ErrWeakTransform) {
		t.Fatalf("CBC + INTEG_NONE: expected ErrWeakTransform, got %v", err)
	}
}

// Transform order must not affect the combined-mode INTEG NONE decision.
func TestTransformOrderingIndependence(t *testing.T) {
	p := ikev2.DefaultPolicy()
	// INTEG NONE listed before the GCM encryption transform.
	body := saBody(proposalBody(1, ikev2.ProtocolIKE,
		transformBody(ikev2.TransformInteg, ikev2.INTEG_NONE, 0),
		transformBody(ikev2.TransformEncryption, ikev2.ENCR_AES_GCM_ICV16, 128),
		transformBody(ikev2.TransformPRF, ikev2.PRF_HMAC_SHA2_256, 0),
		transformBody(ikev2.TransformDH, ikev2.DH_CURVE_25519, 0),
		transformBody(ikev2.TransformESN, ikev2.ESNNoESN, 0),
	))
	sa, err := ikev2.ParseSA(body)
	if err != nil {
		t.Fatalf("parse: %v", err)
	}
	if err := p.CheckSA(sa); err != nil {
		t.Fatalf("reordered GCM proposal should pass: %v", err)
	}
}

// A weak proposal hidden behind a strong one must reject the whole SA.
func TestMultiProposalDowngrade(t *testing.T) {
	e := newTestEngine(t)
	initSPI := spi(8)
	src := net.ParseIP("198.51.100.20")
	_, cookieData := firstContact(t, e, initSPI, src)
	nonce, ok := ikev2.CookieNonce(cookieData)
	if !ok {
		t.Fatal("cookie nonce")
	}

	weak := weakSet(ikev2.ENCR_3DES, ikev2.PRF_HMAC_SHA2_256,
		ikev2.INTEG_HMAC_SHA2_256_128, ikev2.DH_MODP_2048, ikev2.ESNNoESN)
	multiSA := saBody(
		proposalBody(1, ikev2.ProtocolIKE, strongTransforms()...),
		proposalBody(2, ikev2.ProtocolIKE, weak...),
	)
	req := buildInitRequest(initSPI, 0, retryPayloads(multiSA, nonce, cookieData))
	if _, err := e.HandlePacket(req, src); !errors.Is(err, ikev2.ErrWeakTransform) {
		t.Fatalf("multi-proposal downgrade: expected ErrWeakTransform, got %v", err)
	}
}

func TestSAStructureAttacks(t *testing.T) {
	// Non-zero DOI is an IKEv1-style smuggling attempt.
	doiBody := saBody(proposalBody(1, ikev2.ProtocolIKE, strongTransforms()...))
	doiBody[0] = 1
	if _, err := ikev2.ParseSA(doiBody); !errors.Is(err, ikev2.ErrBadDOI) {
		t.Fatalf("non-zero DOI: expected ErrBadDOI, got %v", err)
	}

	// Proposal numbering gap (1 then 3) enables truncation tricks.
	gap := saBody(
		proposalBody(1, ikev2.ProtocolIKE, strongTransforms()...),
		proposalBody(3, ikev2.ProtocolIKE, strongTransforms()...),
	)
	if _, err := ikev2.ParseSA(gap); !errors.Is(err, ikev2.ErrProposalStructure) {
		t.Fatalf("proposal gap: expected ErrProposalStructure, got %v", err)
	}

	// Truncated SA body.
	if _, err := ikev2.ParseSA([]byte{0, 0, 0}); !errors.Is(err, ikev2.ErrSATruncated) {
		t.Fatalf("truncated SA: expected ErrSATruncated, got %v", err)
	}

	// Empty proposal chain.
	if _, err := ikev2.ParseSA([]byte{0, 0, 0, 0}); !errors.Is(err, ikev2.ErrSATruncated) {
		t.Fatalf("empty SA chain: expected ErrSATruncated, got %v", err)
	}

	// Transform count larger than the transforms actually present.
	prop := proposalBody(1, ikev2.ProtocolIKE, strongTransforms()...)
	prop[7] += 1
	if _, err := ikev2.ParseSA(saBody(prop)); err == nil ||
		(!errors.Is(err, ikev2.ErrSATruncated) && !errors.Is(err, ikev2.ErrProposalStructure)) {
		t.Fatalf("phantom transform count: expected truncation/structure error, got %v", err)
	}

	// Strong baseline accepts the well-formed chain.
	sa, err := ikev2.ParseSA(strongSAPayload())
	if err != nil {
		t.Fatalf("strong SA parse: %v", err)
	}
	if err := ikev2.DefaultPolicy().CheckSA(sa); err != nil {
		t.Fatalf("strong SA should pass baseline: %v", err)
	}
}
