package accesscheck_test

import (
	"strings"
	"testing"

	ac "formal.local/w06-3e7d358d54"
)

var (
	testUserSID            = ac.MustParseSID("S-1-5-21-1111111111-2222222222-3333333333-1001")
	testUsersGroupSID      = ac.MustParseSID("S-1-5-32-545")
	testAdminsGroupSID     = ac.MustParseSID("S-1-5-32-544")
	testOtherUserSID       = ac.MustParseSID("S-1-5-21-1111111111-2222222222-3333333333-2002")
	testPackageChildSID    = ac.MustParseSID("S-1-15-2-1111-2222")
	testPackageParentSID   = ac.MustParseSID("S-1-15-2-1111")
	testPackageLookalike   = ac.MustParseSID("S-1-15-2-11110-2222")
	testCapabilitySID      = ac.MustParseSID("S-1-15-3-1001")
	testOtherCapability    = ac.MustParseSID("S-1-15-3-2002")
	testLowIntegritySID    = ac.MustParseSID("S-1-16-4096")
	testMediumIntegritySID = ac.MustParseSID("S-1-16-8192")
)

func testToken() ac.AccessToken {
	return ac.AccessToken{
		User:           testUserSID,
		Groups:         []ac.Group{{SID: testUsersGroupSID, Attributes: ac.SE_GROUP_ENABLED}},
		IntegrityLevel: ac.IntegrityMedium,
	}
}

func tokenWithLevel(level ac.IntegrityLevel) ac.AccessToken {
	token := testToken()
	token.IntegrityLevel = level
	return token
}

func testSecurityDescriptor(dacl *ac.DACL, label *ac.MandatoryLabel, owner ac.SID) ac.SecurityDescriptor {
	return ac.SecurityDescriptor{Owner: owner, IntegrityLabel: label, DACL: dacl}
}

func requireAllowed(t *testing.T, decision ac.Decision) {
	t.Helper()
	if !decision.Allowed || decision.Status != ac.ACCESS_ALLOWED {
		t.Fatalf("expected ACCESS_ALLOWED, got status=%q reason=%q allowed=%v desired=%#x granted=%#x denied=%#x first=%+v second=%+v",
			decision.Status, decision.Reason, decision.Allowed, decision.Desired, decision.Granted, decision.Denied,
			decision.FirstGate, decision.SecondGate)
	}
}

func requireDenied(t *testing.T, decision ac.Decision, reason ac.DenialReason) {
	t.Helper()
	if decision.Allowed || decision.Status != ac.ACCESS_DENIED {
		t.Fatalf("expected ACCESS_DENIED, got status=%q reason=%q allowed=%v decision=%+v",
			decision.Status, decision.Reason, decision.Allowed, decision)
	}
	if reason != "" && decision.Reason != reason {
		t.Fatalf("expected denial reason %q, got %q; decision=%+v", reason, decision.Reason, decision)
	}
}

func TestSIDStrictParsingAndPackageHierarchy(t *testing.T) {
	valid := []struct {
		text string
		want string
	}{
		{"S-1-5-21-111-222-333-1001", "S-1-5-21-111-222-333-1001"},
		{"S-1-5-32-545", "S-1-5-32-545"},
		{"S-1-15-2-1", "S-1-15-2-1"},
		{"S-1-15-2-2", "S-1-15-2-2"},
		{"S-1-15-2-1111-2222", "S-1-15-2-1111-2222"},
		{"S-1-15-3-1001", "S-1-15-3-1001"},
		{"S-1-16-8192", "S-1-16-8192"},
	}
	for _, tc := range valid {
		t.Run(tc.text, func(t *testing.T) {
			sid, err := ac.ParseSID(tc.text)
			if err != nil {
				t.Fatalf("ParseSID returned error: %v", err)
			}
			if got := sid.String(); got != tc.want {
				t.Fatalf("String() = %q, want %q", got, tc.want)
			}
			if !sid.Equal(ac.MustParseSID(tc.text)) {
				t.Fatal("parsed SID does not equal MustParseSID fixture")
			}
		})
	}

	maxSubAuthorities := "S-1-1" + strings.Repeat("-1", ac.SIDMaxSubAuthorities)
	if _, err := ac.ParseSID(maxSubAuthorities); err != nil {
		t.Fatalf("maximum supported subauthorities rejected: %v", err)
	}
	tooManySubAuthorities := "S-1-1" + strings.Repeat("-1", ac.SIDMaxSubAuthorities+1)
	if _, err := ac.ParseSID(tooManySubAuthorities); err == nil {
		t.Fatal("expected more than 15 subauthorities to be rejected")
	}

	invalid := []string{
		"",
		"S-2-1-0",
		"S-1-x-0",
		"S-1-1-01",
		"S-1-01-0",
		"S-1-1-4294967296",
		"S-1-281474976710656-0",
		"S-1-1",
		"S-1-1-",
		"S-1-1-0-",
		"S-1-1--0",
		" S-1-1-0",
		"S-1-1-0 ",
		"S-2-15-2-1",
	}
	for _, text := range invalid {
		t.Run("invalid/"+text, func(t *testing.T) {
			if _, err := ac.ParseSID(text); err == nil {
				t.Fatalf("expected ParseSID(%q) to fail", text)
			}
		})
	}

	if !testPackageChildSID.IsAppPackageSID() {
		t.Fatal("child package SID was not classified as Package SID")
	}
	if testPackageChildSID.IsCapabilitySID() {
		t.Fatal("package SID was incorrectly classified as capability SID")
	}
	if !testCapabilitySID.IsCapabilitySID() {
		t.Fatal("capability SID was not classified")
	}
	if !ac.AllApplicationPackagesSID.IsAppPackageSID() || !ac.AllRestrictedApplicationPackagesSID.IsAppPackageSID() {
		t.Fatal("well-known wildcard package SIDs were not classified")
	}

	parent, ok := testPackageChildSID.ParentPackageSID()
	if !ok {
		t.Fatal("expected direct parent package SID")
	}
	if !parent.Equal(testPackageParentSID) {
		t.Fatalf("parent = %s, want %s", parent, testPackageParentSID)
	}
	if _, ok := ac.AllApplicationPackagesSID.ParentPackageSID(); ok {
		t.Fatal("built-in wildcard package SID must not have a derived parent")
	}
	if !ac.IsDirectPackageChild(testPackageChildSID, testPackageParentSID) {
		t.Fatal("expected direct package-child relationship")
	}
	if ac.IsDirectPackageChild(testPackageChildSID, testPackageLookalike) {
		t.Fatal("segment-prefix lookalike was accepted as direct parent")
	}
	if !ac.IsPackageDescendant(testPackageParentSID, testPackageChildSID) {
		t.Fatal("expected prefix package descendant relationship")
	}
	if ac.IsPackageDescendant(testPackageParentSID, testPackageLookalike) {
		t.Fatal("numeric prefix lookalike was accepted as package descendant")
	}

	lowLevel, ok := ac.IntegrityLevelFromSID(testLowIntegritySID)
	if !ok || lowLevel != ac.IntegrityLow {
		t.Fatalf("low integrity SID mapped to %q, %v", lowLevel, ok)
	}
	mediumLevel, ok := ac.IntegrityLevelFromSID(testMediumIntegritySID)
	if !ok || mediumLevel != ac.IntegrityMedium {
		t.Fatalf("medium integrity SID mapped to %q, %v", mediumLevel, ok)
	}
	if _, ok := ac.IntegrityLevelFromSID(testPackageChildSID); ok {
		t.Fatal("package SID must not map to an integrity level")
	}
}

func TestWindowsConstantLayout(t *testing.T) {
	if ac.ReadControl != 0x00020000 || ac.WriteDAC != 0x00040000 || ac.WriteOwner != 0x00080000 {
		t.Fatal("standard access-right constants do not match Windows ACCESS_MASK layout")
	}
	if ac.SE_GROUP_ENABLED != 0x00000004 || ac.SE_GROUP_USE_FOR_DENY_ONLY != 0x00000010 || ac.SE_GROUP_INTEGRITY != 0x00000020 {
		t.Fatal("group attribute constants do not match WinNT values")
	}
	if ac.AllApplicationPackagesSID.String() != "S-1-15-2-1" {
		t.Fatalf("ALL APPLICATION PACKAGES = %s", ac.AllApplicationPackagesSID)
	}
	if ac.AllRestrictedApplicationPackagesSID.String() != "S-1-15-2-2" {
		t.Fatalf("ALL RESTRICTED APPLICATION PACKAGES = %s", ac.AllRestrictedApplicationPackagesSID)
	}
}

func TestMandatoryIntegrityPrecedesDACL(t *testing.T) {
	write := ac.FileWriteData
	read := ac.FileReadData
	execute := ac.FileExecute
	mediumNoWrite := &ac.MandatoryLabel{Level: ac.IntegrityMedium, Policy: ac.MandatoryNoWriteUp}
	mediumNoRead := &ac.MandatoryLabel{Level: ac.IntegrityMedium, Policy: ac.MandatoryNoReadUp}
	mediumNoExecute := &ac.MandatoryLabel{Level: ac.IntegrityMedium, Policy: ac.MandatoryNoExecuteUp}
	mediumAllPolicy := &ac.MandatoryLabel{
		Level:  ac.IntegrityMedium,
		Policy: ac.MandatoryNoWriteUp | ac.MandatoryNoReadUp | ac.MandatoryNoExecuteUp,
	}

	cases := []struct {
		name        string
		token       ac.AccessToken
		label       *ac.MandatoryLabel
		dacl        *ac.DACL
		desired     ac.AccessMask
		wantAllowed bool
		wantReason  ac.DenialReason
		wantBlocked ac.AccessMask
	}{
		{"low write blocked by no-write-up", tokenWithLevel(ac.IntegrityLow), mediumNoWrite, nil, write, false, ac.ReasonMandatoryIntegrity, write},
		{"low read allowed under no-write-up", tokenWithLevel(ac.IntegrityLow), mediumNoWrite, nil, read, true, ac.ReasonNone, 0},
		{"low read blocked by no-read-up", tokenWithLevel(ac.IntegrityLow), mediumNoRead, nil, read, false, ac.ReasonMandatoryIntegrity, read},
		{"low execute blocked by no-execute-up", tokenWithLevel(ac.IntegrityLow), mediumNoExecute, nil, execute, false, ac.ReasonMandatoryIntegrity, execute},
		{"low combined access blocked", tokenWithLevel(ac.IntegrityLow), mediumAllPolicy, nil, read | write | execute, false, ac.ReasonMandatoryIntegrity, read | write | execute},
		{"high token passes lower label", tokenWithLevel(ac.IntegrityHigh), mediumNoWrite, nil, write, true, ac.ReasonNone, 0},
		{"equal medium passes", tokenWithLevel(ac.IntegrityMedium), mediumNoWrite, nil, write, true, ac.ReasonNone, 0},
		{"equal low passes", tokenWithLevel(ac.IntegrityLow), &ac.MandatoryLabel{Level: ac.IntegrityLow, Policy: ac.MandatoryNoWriteUp}, nil, write, true, ac.ReasonNone, 0},
		{"missing policy does not constrain", tokenWithLevel(ac.IntegrityLow), &ac.MandatoryLabel{Level: ac.IntegrityMedium}, nil, write | read, true, ac.ReasonNone, 0},
		{"write DAC is write-up", tokenWithLevel(ac.IntegrityLow), mediumNoWrite, nil, ac.WriteDAC, false, ac.ReasonMandatoryIntegrity, ac.WriteDAC},
		{"read control is read-up", tokenWithLevel(ac.IntegrityLow), mediumNoRead, nil, ac.ReadControl, false, ac.ReasonMandatoryIntegrity, ac.ReadControl},
		{"MIC runs before an allowing DACL", tokenWithLevel(ac.IntegrityLow), mediumNoWrite, ac.NewDACL(ac.AllowACE(testUserSID, write)), write, false, ac.ReasonMandatoryIntegrity, write},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			descriptor := testSecurityDescriptor(tc.dacl, tc.label, testUserSID)
			decision := ac.AccessCheck(tc.token, descriptor, tc.desired)
			if tc.wantAllowed {
				requireAllowed(t, decision)
				return
			}
			requireDenied(t, decision, tc.wantReason)
			if tc.wantBlocked != 0 && decision.IntegrityBlocked&tc.wantBlocked != tc.wantBlocked {
				t.Fatalf("IntegrityBlocked=%#x does not contain expected bits %#x", decision.IntegrityBlocked, tc.wantBlocked)
			}
		})
	}

	badLevelToken := testToken()
	badLevelToken.IntegrityLevel = "Unknown"
	decision := ac.AccessCheck(badLevelToken, testSecurityDescriptor(nil, mediumNoWrite, testUserSID), write)
	requireDenied(t, decision, ac.ReasonInvalidInput)
}

func TestNullAndEmptyDACLPrincipalSemantics(t *testing.T) {
	token := testToken()
	rights := ac.FileReadData | ac.FileWriteData

	t.Run("nil DACL pointer is NULL DACL and allows all", func(t *testing.T) {
		decision := ac.AccessCheck(token, ac.SecurityDescriptor{Owner: testUserSID, DACL: nil}, rights|ac.GenericAll)
		requireAllowed(t, decision)
	})

	t.Run("zero-entry DACL list denies ordinary data access", func(t *testing.T) {
		decision := ac.AccessCheck(token, ac.SecurityDescriptor{Owner: testUserSID, DACL: ac.NewDACL()}, ac.FileReadData)
		requireDenied(t, decision, ac.ReasonDACL)
		if decision.FirstGate == nil || decision.FirstGate.Pass {
			t.Fatalf("first DACL gate should fail: %+v", decision.FirstGate)
		}
	})

	t.Run("owner receives only READ_CONTROL and WRITE_DAC on empty DACL", func(t *testing.T) {
		for _, desired := range []ac.AccessMask{ac.ReadControl, ac.WriteDAC, ac.ReadControl | ac.WriteDAC} {
			decision := ac.AccessCheck(token, ac.SecurityDescriptor{Owner: testUserSID, DACL: ac.NewDACL()}, desired)
			requireAllowed(t, decision)
		}
	})

	t.Run("owner does not receive data or WRITE_OWNER implicitly", func(t *testing.T) {
		for _, desired := range []ac.AccessMask{ac.FileReadData, ac.FileWriteData, ac.WriteOwner, ac.FileReadData | ac.ReadControl} {
			decision := ac.AccessCheck(token, ac.SecurityDescriptor{Owner: testUserSID, DACL: ac.NewDACL()}, desired)
			requireDenied(t, decision, ac.ReasonDACL)
		}
	})

	t.Run("non-owner gets no implicit standard rights", func(t *testing.T) {
		decision := ac.AccessCheck(token, ac.SecurityDescriptor{Owner: testOtherUserSID, DACL: ac.NewDACL()}, ac.ReadControl)
		requireDenied(t, decision, ac.ReasonDACL)
	})

	t.Run("owner group SID participates in narrow owner rights", func(t *testing.T) {
		adminToken := testToken()
		adminToken.Groups = []ac.Group{{SID: testAdminsGroupSID, Attributes: ac.SE_GROUP_ENABLED}}
		decision := ac.AccessCheck(adminToken, ac.SecurityDescriptor{Owner: testAdminsGroupSID, DACL: ac.NewDACL()}, ac.WriteDAC)
		requireAllowed(t, decision)
	})

	t.Run("zero desired access is covered by an empty DACL", func(t *testing.T) {
		decision := ac.AccessCheck(token, ac.SecurityDescriptor{Owner: testUserSID, DACL: ac.NewDACL()}, 0)
		requireAllowed(t, decision)
	})
}

func TestDACLOrderedAccumulationAndGroupFlags(t *testing.T) {
	token := testToken()
	read := ac.FileReadData
	write := ac.FileWriteData
	readWrite := read | write

	t.Run("matching user allow covers request", func(t *testing.T) {
		dacl := ac.NewDACL(ac.AllowACE(testUserSID, readWrite))
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), readWrite)
		requireAllowed(t, decision)
	})

	t.Run("multiple ordered allows accumulate masks", func(t *testing.T) {
		dacl := ac.NewDACL(
			ac.AllowACE(testUsersGroupSID, read),
			ac.AllowACE(testUsersGroupSID, write),
		)
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), readWrite)
		requireAllowed(t, decision)
	})

	t.Run("unrelated SID ACE is skipped", func(t *testing.T) {
		dacl := ac.NewDACL(ac.AllowACE(testOtherUserSID, readWrite))
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), readWrite)
		requireDenied(t, decision, ac.ReasonDACL)
	})

	t.Run("later allow cannot restore denied bits", func(t *testing.T) {
		dacl := ac.NewDACL(
			ac.DenyACE(testUserSID, write),
			ac.AllowACE(testUserSID, write),
			ac.AllowACE(testUserSID, read),
		)
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), readWrite)
		requireDenied(t, decision, ac.ReasonDACL)
		if decision.Granted != read {
			t.Fatalf("Granted=%#x, want only read bit %#x", decision.Granted, read)
		}
	})

	t.Run("allow before later deny still fails", func(t *testing.T) {
		dacl := ac.NewDACL(
			ac.AllowACE(testUserSID, readWrite),
			ac.DenyACE(testUserSID, write),
		)
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), readWrite)
		requireDenied(t, decision, ac.ReasonDACL)
	})

	t.Run("partial deny only blocks requested combination", func(t *testing.T) {
		dacl := ac.NewDACL(
			ac.AllowACE(testUserSID, readWrite),
			ac.DenyACE(testUserSID, write),
		)
		if decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), read); !decision.Allowed {
			t.Fatalf("read-only request should pass: %+v", decision)
		}
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), readWrite)
		requireDenied(t, decision, ac.ReasonDACL)
	})

	t.Run("disabled group allow ACE is skipped", func(t *testing.T) {
		disabledToken := testToken()
		disabledToken.Groups = []ac.Group{{SID: testUsersGroupSID, Attributes: 0}}
		dacl := ac.NewDACL(ac.AllowACE(testUsersGroupSID, read))
		decision := ac.AccessCheck(disabledToken, testSecurityDescriptor(dacl, nil, testUserSID), read)
		requireDenied(t, decision, ac.ReasonDACL)
	})

	t.Run("disabled group deny ACE is still evaluated", func(t *testing.T) {
		disabledToken := testToken()
		disabledToken.Groups = []ac.Group{{SID: testUsersGroupSID, Attributes: 0}}
		dacl := ac.NewDACL(
			ac.AllowACE(testUserSID, read),
			ac.DenyACE(testUsersGroupSID, read),
		)
		decision := ac.AccessCheck(disabledToken, testSecurityDescriptor(dacl, nil, testUserSID), read)
		requireDenied(t, decision, ac.ReasonDACL)
	})

	t.Run("deny-only group allow ACE is ignored", func(t *testing.T) {
		denyOnlyToken := testToken()
		denyOnlyToken.Groups = []ac.Group{{SID: testUsersGroupSID, Attributes: ac.SE_GROUP_USE_FOR_DENY_ONLY}}
		dacl := ac.NewDACL(ac.AllowACE(testUsersGroupSID, read))
		decision := ac.AccessCheck(denyOnlyToken, testSecurityDescriptor(dacl, nil, testUserSID), read)
		requireDenied(t, decision, ac.ReasonDACL)
	})

	t.Run("deny-only group deny ACE is enforced", func(t *testing.T) {
		denyOnlyToken := testToken()
		denyOnlyToken.Groups = []ac.Group{{SID: testUsersGroupSID, Attributes: ac.SE_GROUP_USE_FOR_DENY_ONLY}}
		dacl := ac.NewDACL(
			ac.AllowACE(testUserSID, read),
			ac.DenyACE(testUsersGroupSID, read),
		)
		decision := ac.AccessCheck(denyOnlyToken, testSecurityDescriptor(dacl, nil, testUserSID), read)
		requireDenied(t, decision, ac.ReasonDACL)
	})

	t.Run("integrity-flagged enabled group can allow", func(t *testing.T) {
		integrityGroupToken := testToken()
		integrityGroupToken.Groups = []ac.Group{{
			SID:        testUsersGroupSID,
			Attributes: ac.SE_GROUP_ENABLED | ac.SE_GROUP_INTEGRITY,
		}}
		dacl := ac.NewDACL(ac.AllowACE(testUsersGroupSID, read))
		decision := ac.AccessCheck(integrityGroupToken, testSecurityDescriptor(dacl, nil, testUserSID), read)
		requireAllowed(t, decision)
	})

	t.Run("group deny overrides user allow", func(t *testing.T) {
		dacl := ac.NewDACL(
			ac.AllowACE(testUserSID, read),
			ac.DenyACE(testUsersGroupSID, read),
		)
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), read)
		requireDenied(t, decision, ac.ReasonDACL)
	})
}

func TestOwnerImplicitRightsCannotEscalate(t *testing.T) {
	token := testToken()

	t.Run("explicit deny blocks implicit READ_CONTROL", func(t *testing.T) {
		dacl := ac.NewDACL(ac.DenyACE(testUserSID, ac.ReadControl))
		decision := ac.AccessCheck(token, ac.SecurityDescriptor{Owner: testUserSID, DACL: dacl}, ac.ReadControl)
		requireDenied(t, decision, ac.ReasonDACL)
		if decision.FirstGate == nil || decision.FirstGate.Denied&ac.ReadControl == 0 {
			t.Fatalf("expected READ_CONTROL in denied mask: %+v", decision.FirstGate)
		}
	})

	t.Run("explicit deny blocks implicit WRITE_DAC", func(t *testing.T) {
		dacl := ac.NewDACL(ac.DenyACE(testUserSID, ac.WriteDAC))
		decision := ac.AccessCheck(token, ac.SecurityDescriptor{Owner: testUserSID, DACL: dacl}, ac.WriteDAC)
		requireDenied(t, decision, ac.ReasonDACL)
	})

	t.Run("unrelated deny does not block owner standard right", func(t *testing.T) {
		dacl := ac.NewDACL(ac.DenyACE(testUserSID, ac.FileWriteData))
		decision := ac.AccessCheck(token, ac.SecurityDescriptor{Owner: testUserSID, DACL: dacl}, ac.ReadControl)
		requireAllowed(t, decision)
	})

	t.Run("owner cannot use ownership as data access", func(t *testing.T) {
		dacl := ac.NewDACL(ac.AllowACE(testUserSID, ac.FileReadData))
		decision := ac.AccessCheck(token, ac.SecurityDescriptor{Owner: testUserSID, DACL: dacl}, ac.FileReadData|ac.FileWriteData)
		requireDenied(t, decision, ac.ReasonDACL)
	})
}

func appContainerToken(lpac bool) ac.AccessToken {
	token := testToken()
	token.IsAppContainer = true
	token.PackageSID = testPackageChildSID
	token.CapabilitySIDs = []ac.SID{testCapabilitySID}
	token.IsLPAC = lpac
	return token
}

func containerDACL(secondPrincipal ac.SID, mask ac.AccessMask) *ac.DACL {
	return ac.NewDACL(
		ac.AllowACE(testUserSID, mask),
		ac.AllowACE(secondPrincipal, mask),
	)
}

func TestAppContainerRequiresBothGates(t *testing.T) {
	rights := ac.FileReadData | ac.FileWriteData

	t.Run("second gate accepts package parent capability and app wildcard", func(t *testing.T) {
		secondPrincipals := []struct {
			name string
			sid  ac.SID
		}{
			{"exact package", testPackageChildSID},
			{"direct parent package", testPackageParentSID},
			{"granted capability", testCapabilitySID},
			{"all application packages", ac.AllApplicationPackagesSID},
		}
		for _, tc := range secondPrincipals {
			t.Run(tc.name, func(t *testing.T) {
				token := appContainerToken(false)
				dacl := containerDACL(tc.sid, rights)
				decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), rights)
				requireAllowed(t, decision)
				if decision.FirstGate == nil || !decision.FirstGate.Pass {
					t.Fatalf("first gate failed: %+v", decision.FirstGate)
				}
				if decision.SecondGate == nil || !decision.SecondGate.Pass {
					t.Fatalf("second gate failed: %+v", decision.SecondGate)
				}
			})
		}
	})

	t.Run("first gate can use enabled regular group", func(t *testing.T) {
		token := appContainerToken(false)
		dacl := ac.NewDACL(
			ac.AllowACE(testUsersGroupSID, rights),
			ac.AllowACE(testPackageChildSID, rights),
		)
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), rights)
		requireAllowed(t, decision)
	})

	t.Run("user-only DACL fails package gate", func(t *testing.T) {
		token := appContainerToken(false)
		dacl := ac.NewDACL(ac.AllowACE(testUserSID, rights))
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), rights)
		requireDenied(t, decision, ac.ReasonSecondGate)
		if decision.FirstGate == nil || !decision.FirstGate.Pass {
			t.Fatalf("first gate should pass: %+v", decision.FirstGate)
		}
		if decision.SecondGate == nil || decision.SecondGate.Pass {
			t.Fatalf("second gate should fail: %+v", decision.SecondGate)
		}
	})

	t.Run("package-only DACL fails user gate", func(t *testing.T) {
		token := appContainerToken(false)
		dacl := ac.NewDACL(ac.AllowACE(testPackageChildSID, rights))
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), rights)
		requireDenied(t, decision, ac.ReasonFirstGate)
		if decision.FirstGate == nil || decision.FirstGate.Pass {
			t.Fatalf("first gate should fail: %+v", decision.FirstGate)
		}
		if decision.SecondGate == nil || !decision.SecondGate.Pass {
			t.Fatalf("second gate should pass: %+v", decision.SecondGate)
		}
	})

	t.Run("segment lookalike package does not satisfy parent gate", func(t *testing.T) {
		token := appContainerToken(false)
		dacl := containerDACL(testPackageLookalike, rights)
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), rights)
		requireDenied(t, decision, ac.ReasonSecondGate)
	})

	t.Run("ungranted capability does not satisfy package gate", func(t *testing.T) {
		token := appContainerToken(false)
		dacl := containerDACL(testOtherCapability, rights)
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), rights)
		requireDenied(t, decision, ac.ReasonSecondGate)
	})

	t.Run("NULL DACL passes both gates", func(t *testing.T) {
		token := appContainerToken(false)
		decision := ac.AccessCheck(token, ac.SecurityDescriptor{Owner: testUserSID, DACL: nil}, rights)
		requireAllowed(t, decision)
	})

	t.Run("empty DACL fails both gates", func(t *testing.T) {
		token := appContainerToken(false)
		decision := ac.AccessCheck(token, ac.SecurityDescriptor{Owner: testOtherUserSID, DACL: ac.NewDACL()}, rights)
		requireDenied(t, decision, ac.ReasonFirstGate)
		if decision.FirstGate == nil || decision.FirstGate.Pass || decision.SecondGate == nil || decision.SecondGate.Pass {
			t.Fatalf("both gates should fail: first=%+v second=%+v", decision.FirstGate, decision.SecondGate)
		}
	})

	t.Run("deny in first gate blocks dual verdict", func(t *testing.T) {
		token := appContainerToken(false)
		dacl := ac.NewDACL(
			ac.DenyACE(testUserSID, rights),
			ac.AllowACE(testUserSID, rights),
			ac.AllowACE(testPackageChildSID, rights),
		)
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), rights)
		requireDenied(t, decision, ac.ReasonFirstGate)
		if decision.FirstGate == nil || decision.FirstGate.Pass || decision.SecondGate == nil || !decision.SecondGate.Pass {
			t.Fatalf("expected first gate denial and second gate pass: first=%+v second=%+v", decision.FirstGate, decision.SecondGate)
		}
	})

	t.Run("deny in second gate blocks dual verdict despite later allow", func(t *testing.T) {
		token := appContainerToken(false)
		dacl := ac.NewDACL(
			ac.AllowACE(testUserSID, rights),
			ac.DenyACE(testPackageChildSID, rights),
			ac.AllowACE(testPackageChildSID, rights),
		)
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), rights)
		requireDenied(t, decision, ac.ReasonSecondGate)
		if decision.FirstGate == nil || !decision.FirstGate.Pass || decision.SecondGate == nil || decision.SecondGate.Pass {
			t.Fatalf("expected first gate pass and second gate denial: first=%+v second=%+v", decision.FirstGate, decision.SecondGate)
		}
	})
}

func TestLPACBlocksBroadApplicationPackagesWildcard(t *testing.T) {
	read := ac.FileReadData

	t.Run("wildcard and explicit LPAC principals", func(t *testing.T) {
		cases := []struct {
			name        string
			second      ac.SID
			wantAllowed bool
			wantReason  ac.DenialReason
		}{
			{"broad ALL APPLICATION PACKAGES denied", ac.AllApplicationPackagesSID, false, ac.ReasonLPACSecondGate},
			{"ALL RESTRICTED APPLICATION PACKAGES allowed", ac.AllRestrictedApplicationPackagesSID, true, ac.ReasonNone},
			{"exact LPAC package allowed", testPackageChildSID, true, ac.ReasonNone},
			{"direct parent package allowed", testPackageParentSID, true, ac.ReasonNone},
			{"granted capability allowed", testCapabilitySID, true, ac.ReasonNone},
		}
		for _, tc := range cases {
			t.Run(tc.name, func(t *testing.T) {
				token := appContainerToken(true)
				dacl := ac.NewDACL(
					ac.AllowACE(testUserSID, read),
					ac.AllowACE(tc.second, read),
				)
				decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), read)
				if tc.wantAllowed {
					requireAllowed(t, decision)
					return
				}
				requireDenied(t, decision, tc.wantReason)
				if decision.SecondGate == nil || decision.SecondGate.Pass {
					t.Fatalf("LPAC second gate should reject broad wildcard: %+v", decision.SecondGate)
				}
			})
		}
	})

	t.Run("broad wildcard injected into capability list is filtered", func(t *testing.T) {
		token := appContainerToken(true)
		token.CapabilitySIDs = append(token.CapabilitySIDs, ac.AllApplicationPackagesSID)
		dacl := ac.NewDACL(
			ac.AllowACE(testUserSID, read),
			ac.AllowACE(ac.AllApplicationPackagesSID, read),
		)
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), read)
		requireDenied(t, decision, ac.ReasonLPACSecondGate)
	})

	t.Run("broad wildcard used as PackageSID is filtered", func(t *testing.T) {
		token := appContainerToken(true)
		token.PackageSID = ac.AllApplicationPackagesSID
		dacl := ac.NewDACL(
			ac.AllowACE(testUserSID, read),
			ac.AllowACE(ac.AllApplicationPackagesSID, read),
		)
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), read)
		requireDenied(t, decision, ac.ReasonLPACSecondGate)
	})

	t.Run("LPAC restricted wildcard works without other package capabilities", func(t *testing.T) {
		token := testToken()
		token.IsLPAC = true
		dacl := ac.NewDACL(
			ac.AllowACE(testUserSID, read),
			ac.AllowACE(ac.AllRestrictedApplicationPackagesSID, read),
		)
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), read)
		requireAllowed(t, decision)
	})

	t.Run("ordinary AppContainer cannot use restricted-only ACE", func(t *testing.T) {
		token := appContainerToken(false)
		dacl := ac.NewDACL(
			ac.AllowACE(testUserSID, read),
			ac.AllowACE(ac.AllRestrictedApplicationPackagesSID, read),
		)
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, nil, testUserSID), read)
		requireDenied(t, decision, ac.ReasonSecondGate)
	})

	t.Run("MIC is evaluated before LPAC dual gates", func(t *testing.T) {
		token := appContainerToken(true)
		token.IntegrityLevel = ac.IntegrityLow
		label := &ac.MandatoryLabel{Level: ac.IntegrityMedium, Policy: ac.MandatoryNoReadUp}
		dacl := ac.NewDACL(
			ac.AllowACE(testUserSID, read),
			ac.AllowACE(ac.AllRestrictedApplicationPackagesSID, read),
		)
		decision := ac.AccessCheck(token, testSecurityDescriptor(dacl, label, testUserSID), read)
		requireDenied(t, decision, ac.ReasonMandatoryIntegrity)
	})
}

func TestInvalidAccessCheckInputsFailClosed(t *testing.T) {
	t.Run("invalid token user", func(t *testing.T) {
		token := testToken()
		token.User = ac.SID{Revision: 1, Authority: 15}
		decision := ac.AccessCheck(token, ac.SecurityDescriptor{DACL: ac.NewDACL()}, ac.FileReadData)
		requireDenied(t, decision, ac.ReasonInvalidInput)
	})

	t.Run("invalid ACE SID", func(t *testing.T) {
		token := testToken()
		dacl := ac.NewDACL(ac.AllowACE(ac.SID{Revision: 1, Authority: 5}, ac.FileReadData))
		decision := ac.AccessCheck(token, ac.SecurityDescriptor{Owner: testUserSID, DACL: dacl}, ac.FileReadData)
		requireDenied(t, decision, ac.ReasonInvalidInput)
	})

	t.Run("unknown ACE type", func(t *testing.T) {
		token := testToken()
		dacl := &ac.DACL{ACEs: []ac.ACE{{Type: ac.ACEType(99), SID: testUserSID, Mask: ac.FileReadData}}}
		decision := ac.AccessCheck(token, ac.SecurityDescriptor{Owner: testUserSID, DACL: dacl}, ac.FileReadData)
		requireDenied(t, decision, ac.ReasonInvalidInput)
	})
}
