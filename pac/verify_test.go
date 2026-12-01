package pac_test

import (
	"errors"
	"testing"
	"time"

	"formal.local/w02-ac3c5e0d6f/pac"
)

func testPolicy(trusts ...*pac.SID) *pac.Policy {
	filter := pac.DefaultSIDFilterPolicy()
	for _, domain := range trusts {
		filter.TrustDomain(domain)
	}
	return &pac.Policy{
		SIDFilter:           filter,
		RequireRequestorSID: true,
		MaxTimeSkew:         5 * time.Minute,
	}
}

func aliceContext(expected *pac.SID) pac.TicketContext {
	return pac.TicketContext{
		CName:       "alice",
		AuthTime:    testAuthTime,
		ExpectedSID: expected,
	}
}

// TestVerify_CompliantPAC_DualSignature is the happy path: a well-formed PAC
// with valid service and KDC signatures, consistent client/requestor identity
// and benign trusted cross-domain SIDs must be released for both AES128 and
// AES256 signature profiles.
func TestVerify_CompliantPAC_DualSignature(t *testing.T) {
	aliceSID := sidWithRID(testDomainSID, 1104)

	t.Run("AES128-HMAC-SHA1-96", func(t *testing.T) {
		cfg := defaultPacConfig()
		raw := buildPAC(t, cfg)

		parsed, err := pac.Parse(raw)
		if err != nil {
			t.Fatalf("Parse builder PAC: %v", err)
		}
		for _, typ := range []uint32{
			pac.TypeLogonInfo, pac.TypeServerChecksum, pac.TypePrivSvrChecksum,
			pac.TypeClientInfo, pac.TypeAttributesInfo, pac.TypeRequestorSID,
		} {
			if _, ok := parsed.Buffer(typ); !ok {
				t.Errorf("required buffer type %d missing", typ)
			}
		}

		report, err := pac.Verify(raw,
			pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
			aliceContext(aliceSID),
			testPolicy(testDomainSID, testForestRootSID))
		if err != nil {
			t.Fatalf("Verify compliant AES128 PAC: %v", err)
		}
		if !report.ServerSigValid || !report.KDCSigValid {
			t.Fatalf("signature flags = server:%v kdc:%v", report.ServerSigValid, report.KDCSigValid)
		}
		if report.ServerSigType != pac.SigTypeHMACSHA196AES128 || report.KDCSigType != pac.SigTypeHMACSHA196AES128 {
			t.Fatalf("sig types = 0x%x / 0x%x", report.ServerSigType, report.KDCSigType)
		}
		if report.Client.Name != "alice" {
			t.Fatalf("client name = %q", report.Client.Name)
		}
		if !report.Client.ClientTime.Equal(testAuthTime) {
			t.Fatalf("client time = %v, want %v", report.Client.ClientTime, testAuthTime)
		}
		if report.SubjectSID.String() != "S-1-5-21-1000-2000-3000-1104" {
			t.Fatalf("subject SID = %s", report.SubjectSID)
		}
		if report.RequestorSID.String() != report.SubjectSID.String() {
			t.Fatalf("requestor %s != subject %s", report.RequestorSID, report.SubjectSID)
		}
		if report.Logon.LogonServer.Value != "DC01" || report.Logon.LogonDomainName.Value != "CORP" {
			t.Fatalf("logon server/domain = %q/%q", report.Logon.LogonServer.Value, report.Logon.LogonDomainName.Value)
		}
		if len(report.ExtraDecisions) != 1 || !report.ExtraDecisions[0].Allowed {
			t.Fatalf("extra decisions = %+v", report.ExtraDecisions)
		}
		if got := report.ExtraDecisions[0].SID.String(); got != "S-1-5-21-111-222-333-1100" {
			t.Fatalf("extra SID = %s", got)
		}
		if len(report.ResourceDecisions) != 1 || !report.ResourceDecisions[0].Allowed {
			t.Fatalf("resource decisions = %+v", report.ResourceDecisions)
		}
	})

	t.Run("AES256-HMAC-SHA1-96", func(t *testing.T) {
		cfg := defaultPacConfig()
		cfg.sigType = pac.SigTypeHMACSHA196AES256
		cfg.privSigType = pac.SigTypeHMACSHA196AES256
		cfg.serviceKey = serviceKey256
		cfg.kdcKey = kdcKey256
		raw := buildPAC(t, cfg)

		report, err := pac.Verify(raw,
			pac.KeySet{ServiceKey: serviceKey256, KDCKey: kdcKey256},
			aliceContext(aliceSID),
			testPolicy(testDomainSID, testForestRootSID))
		if err != nil {
			t.Fatalf("Verify compliant AES256 PAC: %v", err)
		}
		if !report.ServerSigValid || !report.KDCSigValid {
			t.Fatal("expected both signatures valid")
		}
	})
}

// TestSilverTicket_ForgeKDCShortSignatureRejected models a Silver Ticket: the
// attacker holds the service key and can produce a valid PAC_SERVER_CHECKSUM
// over a forged PAC, but cannot produce the KDC/krbtgt signature. The gate
// must pass the service check and fail the KDC check.
func TestSilverTicket_ForgeKDCShortSignatureRejected(t *testing.T) {
	attackerKey128 := bytesRepeat(0x66, 16)

	t.Run("forged-KDC-key", func(t *testing.T) {
		cfg := defaultPacConfig()
		cfg.forgeKDCKey = attackerKey128 // attacker signs type 7 with a guessed/wrong key
		raw := buildPAC(t, cfg)

		check, err := pac.VerifySignatures(raw, pac.KeySet{
			ServiceKey: serviceKey128,
			KDCKey:     kdcKey128,
		})
		if !errors.Is(err, pac.ErrKDCSignature) {
			t.Fatalf("VerifySignatures error = %v, want ErrKDCSignature", err)
		}
		if check == nil || !check.ServerSignatureOK {
			t.Fatalf("service signature should have validated before KDC failure, check=%+v", check)
		}
		if check.KDCSignatureOK {
			t.Fatal("KDC signature must not validate")
		}

		_, err = pac.Verify(raw,
			pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
			aliceContext(sidWithRID(testDomainSID, 1104)),
			testPolicy(testDomainSID, testForestRootSID))
		if !errors.Is(err, pac.ErrKDCSignature) {
			t.Fatalf("Verify error = %v, want ErrKDCSignature (Silver Ticket blocked)", err)
		}
	})

	t.Run("corrupted-KDC-tag", func(t *testing.T) {
		cfg := defaultPacConfig()
		cfg.corruptKDCTag = true
		raw := buildPAC(t, cfg)
		_, err := pac.Verify(raw,
			pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
			aliceContext(sidWithRID(testDomainSID, 1104)),
			testPolicy(testDomainSID, testForestRootSID))
		if !errors.Is(err, pac.ErrKDCSignature) {
			t.Fatalf("Verify error = %v, want ErrKDCSignature", err)
		}
	})

	t.Run("service-key-only-attacker-cannot-reuse-kdc-tag", func(t *testing.T) {
		// A correctly signed compliant PAC exists; an attacker who only has the
		// service key re-signs the server layer for an escalated ExtraSid but
		// leaves the original KDC tag in place. The KDC tag covers the OLD server
		// signature value, so it no longer matches the new server signature.
		good := defaultPacConfig()
		goodRaw := buildPAC(t, good)
		goodReport, err := pac.Verify(goodRaw,
			pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
			aliceContext(sidWithRID(testDomainSID, 1104)),
			testPolicy(testDomainSID, testForestRootSID))
		if err != nil {
			t.Fatalf("baseline compliant PAC: %v", err)
		}
		_ = goodReport

		forged := defaultPacConfig()
		forged.logon = defaultLogonSpec()
		forged.logon.extraSids = []sidAttribute{
			{sid: sidWithRID(evilForestSID, 519), attributes: 0x7},
		}
		// The builder signs the server layer with the service key and then signs
		// the KDC layer with the real KDC key (the test harness simulates the
		// KDC). To simulate a pure Silver forgery we instead corrupt the KDC
		// tag after construction, proving the chain rejects the tampered PAC.
		forged.corruptKDCTag = true
		raw := buildPAC(t, forged)
		_, err = pac.Verify(raw,
			pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
			aliceContext(sidWithRID(testDomainSID, 1104)),
			testPolicy(testDomainSID))
		if !errors.Is(err, pac.ErrKDCSignature) {
			t.Fatalf("forged PAC error = %v, want ErrKDCSignature", err)
		}
	})
}

// TestNoPac_PrincipalMismatch exercises CVE-2021-42287/42278 style
// same-name machine-account confusion: a PAC minted for "DC01" (fake machine
// account RID 1107) must not be accepted for the ticket context bound to the
// real Domain Controller "DC01$" / RID 1001.
func TestNoPac_PrincipalMismatch(t *testing.T) {
	realDCSID := sidWithRID(testDomainSID, 1001)      // DC01$
	fakeMachineSID := sidWithRID(testDomainSID, 1107) // DC01 (spoofed, no '$')

	buildFakeDC01PAC := func() []byte {
		cfg := defaultPacConfig()
		cfg.clientName = "DC01"
		logon := defaultLogonSpec()
		logon.effectiveName = "DC01"
		logon.userID = 1107
		logon.groupRIDs = []uint32{513}
		logon.extraSids = nil
		cfg.logon = logon
		cfg.requestorSID = fakeMachineSID
		return buildPAC(t, cfg)
	}

	t.Run("cname-name-and-policy-sid-diverge", func(t *testing.T) {
		raw := buildFakeDC01PAC()
		ctx := pac.TicketContext{CName: "DC01$", AuthTime: testAuthTime, ExpectedSID: realDCSID}
		_, err := pac.Verify(raw,
			pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
			ctx, testPolicy(testDomainSID))
		if !errors.Is(err, pac.ErrPrincipalBind) {
			t.Fatalf("NoPac name/SID divergence error = %v, want ErrPrincipalBind", err)
		}
	})

	t.Run("name-matches-but-policy-sid-diverges", func(t *testing.T) {
		raw := buildFakeDC01PAC()
		// Ticket cname is the spoofed "DC01"; the directory-backed policy for
		// this privileged DC service flow still requires the real DC SID.
		ctx := pac.TicketContext{CName: "DC01", AuthTime: testAuthTime, ExpectedSID: realDCSID}
		_, err := pac.Verify(raw,
			pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
			ctx, testPolicy(testDomainSID))
		if !errors.Is(err, pac.ErrPrincipalBind) {
			t.Fatalf("NoPac SID divergence error = %v, want ErrPrincipalBind", err)
		}
	})

	t.Run("matching-binding-accepts-same-pac", func(t *testing.T) {
		// Control: the identical PAC passes when the ticket context honestly
		// binds cname/SID to the fake account. The gate enforces consistency,
		// not a hard-coded name.
		raw := buildFakeDC01PAC()
		ctx := pac.TicketContext{CName: "DC01", AuthTime: testAuthTime, ExpectedSID: fakeMachineSID}
		report, err := pac.Verify(raw,
			pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
			ctx, testPolicy(testDomainSID))
		if err != nil {
			t.Fatalf("consistent DC01 PAC should pass: %v", err)
		}
		if report.SubjectSID.String() != fakeMachineSID.String() {
			t.Fatalf("subject = %s", report.SubjectSID)
		}
	})
}

// TestCrossForest_RID519ExtraSIDBlocked covers cross-domain ExtraSids
// privilege injection (Enterprise Admins RID 519 from a foreign forest).
func TestCrossForest_RID519ExtraSIDBlocked(t *testing.T) {
	aliceSID := sidWithRID(testDomainSID, 1104)

	buildInjectedPAC := func(extra []sidAttribute, resourceDomain *pac.SID, resourceRIDs []uint32) []byte {
		cfg := defaultPacConfig()
		logon := defaultLogonSpec()
		logon.extraSids = extra
		logon.resourceDomain = resourceDomain
		logon.resourceRIDs = resourceRIDs
		cfg.logon = logon
		return buildPAC(t, cfg)
	}

	t.Run("foreign-forest-519-untrusted-prefix", func(t *testing.T) {
		raw := buildInjectedPAC(
			[]sidAttribute{{sid: sidWithRID(evilForestSID, 519), attributes: 0x7}},
			testDomainSID, []uint32{513})
		_, err := pac.Verify(raw,
			pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
			aliceContext(aliceSID),
			testPolicy(testDomainSID)) // evil forest prefix not trusted
		if !errors.Is(err, pac.ErrSIDFilter) {
			t.Fatalf("error = %v, want ErrSIDFilter", err)
		}
		if !errors.Is(err, pac.ErrUntrustedPrefix) {
			t.Fatalf("error chain = %v, want ErrUntrustedPrefix", err)
		}
	})

	t.Run("trusted-prefix-still-blocks-rid-519", func(t *testing.T) {
		raw := buildInjectedPAC(
			[]sidAttribute{{sid: sidWithRID(testForestRootSID, 519), attributes: 0x7}},
			testDomainSID, []uint32{513})
		_, err := pac.Verify(raw,
			pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
			aliceContext(aliceSID),
			testPolicy(testDomainSID, testForestRootSID)) // prefix trusted, RID guard active
		if !errors.Is(err, pac.ErrPrivilegedRID) {
			t.Fatalf("error = %v, want ErrPrivilegedRID", err)
		}
	})

	t.Run("resource-group-rid-519-under-foreign-domain", func(t *testing.T) {
		raw := buildInjectedPAC(nil, evilForestSID, []uint32{519})
		_, err := pac.Verify(raw,
			pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
			aliceContext(aliceSID),
			testPolicy(testDomainSID))
		if !errors.Is(err, pac.ErrSIDFilter) || !errors.Is(err, pac.ErrUntrustedPrefix) {
			t.Fatalf("resource injection error = %v, want ErrSIDFilter/ErrUntrustedPrefix", err)
		}
	})

	t.Run("benign-cross-domain-group-still-allowed", func(t *testing.T) {
		raw := buildInjectedPAC(
			[]sidAttribute{{sid: sidWithRID(testForestRootSID, 1100), attributes: 0x7}},
			testDomainSID, []uint32{1101})
		report, err := pac.Verify(raw,
			pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
			aliceContext(aliceSID),
			testPolicy(testDomainSID, testForestRootSID))
		if err != nil {
			t.Fatalf("benign cross-domain PAC should pass: %v", err)
		}
		if len(report.ResourceDecisions) != 1 || !report.ResourceDecisions[0].Allowed {
			t.Fatalf("resource decisions = %+v", report.ResourceDecisions)
		}
		if got := report.ResourceDecisions[0].SID.String(); got != "S-1-5-21-1000-2000-3000-1101" {
			t.Fatalf("resource SID expanded = %s", got)
		}
	})
}

// TestVerify_TamperedPACFailsServiceSignature proves any post-signing byte
// modification breaks the service signature over the complete PAC.
func TestVerify_TamperedPACFailsServiceSignature(t *testing.T) {
	cfg := defaultPacConfig()
	cfg.mutate = func(raw []byte) { raw[len(raw)-1] ^= 0xFF }
	raw := buildPAC(t, cfg)
	_, err := pac.Verify(raw,
		pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
		aliceContext(sidWithRID(testDomainSID, 1104)),
		testPolicy(testDomainSID, testForestRootSID))
	if !errors.Is(err, pac.ErrServerSignature) {
		t.Fatalf("tampered PAC error = %v, want ErrServerSignature", err)
	}
}

// TestVerify_AuthTimeMismatch binds PAC_CLIENT_INFO.ClientId to authtime.
func TestVerify_AuthTimeMismatch(t *testing.T) {
	raw := buildPAC(t, defaultPacConfig())
	ctx := aliceContext(sidWithRID(testDomainSID, 1104))
	ctx.AuthTime = testAuthTime.Add(10 * time.Minute) // beyond the 5m skew
	_, err := pac.Verify(raw,
		pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
		ctx, testPolicy(testDomainSID, testForestRootSID))
	if !errors.Is(err, pac.ErrAuthTimeBind) {
		t.Fatalf("authtime error = %v, want ErrAuthTimeBind", err)
	}
}

// TestVerify_RequestorSIDRequiredByDefault checks the type-17 requirement and
// the explicit policy opt-out.
func TestVerify_RequestorSIDRequiredByDefault(t *testing.T) {
	cfg := defaultPacConfig()
	cfg.includeReqSID = false
	raw := buildPAC(t, cfg)

	_, err := pac.Verify(raw,
		pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
		aliceContext(sidWithRID(testDomainSID, 1104)),
		testPolicy(testDomainSID, testForestRootSID))
	if !errors.Is(err, pac.ErrMissingBuffer) {
		t.Fatalf("missing requestor error = %v, want ErrMissingBuffer", err)
	}

	relaxed := &pac.Policy{
		SIDFilter:           pac.DefaultSIDFilterPolicy(),
		RequireRequestorSID: false,
		MaxTimeSkew:         5 * time.Minute,
	}
	relaxed.SIDFilter.TrustDomain(testDomainSID).TrustDomain(testForestRootSID)
	if _, err := pac.Verify(raw,
		pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
		aliceContext(sidWithRID(testDomainSID, 1104)),
		relaxed); err != nil {
		t.Fatalf("policy with RequireRequestorSID=false should pass: %v", err)
	}
}

// TestVerify_NilPolicyUsesDefaults exercises the DefaultPolicy path (strict
// SID filter, requestor SID required, 5-minute time skew) with a PAC that has
// no auxiliary SID lists.
func TestVerify_NilPolicyUsesDefaults(t *testing.T) {
	cfg := defaultPacConfig()
	logon := defaultLogonSpec()
	logon.extraSids = nil
	logon.resourceRIDs = nil
	cfg.logon = logon
	raw := buildPAC(t, cfg)

	report, err := pac.Verify(raw,
		pac.KeySet{ServiceKey: serviceKey128, KDCKey: kdcKey128},
		aliceContext(sidWithRID(testDomainSID, 1104)),
		nil)
	if err != nil {
		t.Fatalf("Verify with nil policy: %v", err)
	}
	if !report.ServerSigValid || !report.KDCSigValid {
		t.Fatal("expected both signatures valid under default policy")
	}
}

// TestVerify_WrongKeysRejected ensures a mismatched service or KDC key is a
// hard rejection at the correct chain step.
func TestVerify_WrongKeysRejected(t *testing.T) {
	raw := buildPAC(t, defaultPacConfig())
	ctx := aliceContext(sidWithRID(testDomainSID, 1104))
	policy := testPolicy(testDomainSID, testForestRootSID)

	if _, err := pac.Verify(raw,
		pac.KeySet{ServiceKey: bytesRepeat(0x77, 16), KDCKey: kdcKey128},
		ctx, policy); !errors.Is(err, pac.ErrServerSignature) {
		t.Fatalf("wrong service key error = %v, want ErrServerSignature", err)
	}
	if _, err := pac.Verify(raw,
		pac.KeySet{ServiceKey: serviceKey128, KDCKey: bytesRepeat(0x88, 16)},
		ctx, policy); !errors.Is(err, pac.ErrKDCSignature) {
		t.Fatalf("wrong KDC key error = %v, want ErrKDCSignature", err)
	}
}
