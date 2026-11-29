package kerberos

import (
	"bytes"
	"errors"
	"strings"
	"testing"
	"time"
)

func fixedNow() time.Time {
	return time.Date(2026, 11, 30, 4, 0, 0, 0, time.UTC)
}

func validEncTicketSpec(now time.Time) encTicketSpec {
	start := now.Add(-time.Minute)
	renew := now.Add(8 * time.Hour)
	return encTicketSpec{
		flags:     TicketFlags(0).With(FlagRenewable, true).With(FlagForwardable, true),
		authTime:  now.Add(-2 * time.Minute),
		startTime: &start,
		endTime:   now.Add(4 * time.Hour),
		renewTill: &renew,
	}
}

func TestParseAndValidateASAndTGSReplies(t *testing.T) {
	now := fixedNow()
	policy := TicketPolicy{Now: now}
	encDER := buildEncTicketPart(t, validEncTicketSpec(now))
	ticket, err := ParseEncTicketPart(encDER)
	if err != nil {
		t.Fatalf("ParseEncTicketPart: %v", err)
	}
	if err := ticket.Validate(policy); err != nil {
		t.Fatalf("Validate: %v", err)
	}
	if got := ticket.EffectiveStartTime(); !got.Equal(now.Add(-time.Minute)) {
		t.Fatalf("effective starttime = %v", got)
	}

	asDER := buildKDCReply(t, kdcReplySpec{})
	as, err := ParseASREP(asDER)
	if err != nil {
		t.Fatalf("ParseASREP: %v", err)
	}
	if as.Pvno != 5 || as.MsgType != MessageTypeASReply {
		t.Fatalf("unexpected AS-REP header: pvno=%d msg=%d", as.Pvno, as.MsgType)
	}
	if as.CName.NameString[0] != "alice" || as.Ticket.SName.String() != "HTTP/server.example.com" {
		t.Fatalf("unexpected principals: %#v %#v", as.CName, as.Ticket.SName)
	}

	tgsDER := buildKDCReply(t, kdcReplySpec{application: ApplicationTGSReply, messageType: MessageTypeTGSReply})
	tgs, err := ParseTGSREP(tgsDER)
	if err != nil {
		t.Fatalf("ParseTGSREP: %v", err)
	}
	if tgs.MsgType != MessageTypeTGSReply {
		t.Fatalf("unexpected TGS msg-type %d", tgs.MsgType)
	}

	reqDER := buildAPReq(t, ETypeAES256CTSHMACSHA1)
	req, err := ParseAPReq(reqDER)
	if err != nil {
		t.Fatalf("ParseAPReq: %v", err)
	}
	if req.MsgType != MessageTypeAPReq || req.Ticket.TktVNO != 5 {
		t.Fatalf("unexpected AP-REQ: %#v", req)
	}
}

func TestStartTimeFallsBackToAuthTime(t *testing.T) {
	now := fixedNow()
	spec := validEncTicketSpec(now)
	spec.startTime = nil
	ticket, err := ParseEncTicketPart(buildEncTicketPart(t, spec))
	if err != nil {
		t.Fatal(err)
	}
	if !ticket.EffectiveStartTime().Equal(spec.authTime) {
		t.Fatalf("fallback starttime = %v, want %v", ticket.EffectiveStartTime(), spec.authTime)
	}
	if err := ticket.Validate(TicketPolicy{Now: now}); err != nil {
		t.Fatalf("Validate with fallback starttime: %v", err)
	}
}

func TestKDCResponseNonceAndApplicationBinding(t *testing.T) {
	now := fixedNow()
	reply, err := ParseTGSREP(buildKDCReply(t, kdcReplySpec{application: ApplicationTGSReply, messageType: MessageTypeTGSReply}))
	if err != nil {
		t.Fatal(err)
	}
	encDER := buildEncKDCRepPart(t, encKDCRepPartSpec{
		application: ApplicationEncTGSRepPart,
		nonce:       0x10203040,
		flags:       validEncTicketSpec(now).flags,
		authTime:    now.Add(-2 * time.Minute),
		startTime:   validEncTicketSpec(now).startTime,
		endTime:     now.Add(4 * time.Hour),
		renewTill:   validEncTicketSpec(now).renewTill,
	})
	enc, err := ParseEncKDCRepPart(encDER)
	if err != nil {
		t.Fatal(err)
	}
	if err := ValidateKDCResponse(reply, enc, 0x10203040, TicketPolicy{Now: now}); err != nil {
		t.Fatalf("ValidateKDCResponse: %v", err)
	}
	if err := ValidateKDCResponse(reply, enc, 0x10203041, TicketPolicy{Now: now}); !errors.Is(err, ErrNonceMismatch) {
		t.Fatalf("nonce mismatch error = %v", err)
	}

	wrongApp, err := ParseEncKDCRepPart(buildEncKDCRepPart(t, encKDCRepPartSpec{
		application: ApplicationEncASRepPart,
		nonce:       0x10203040,
		flags:       validEncTicketSpec(now).flags,
		authTime:    now.Add(-2 * time.Minute),
		startTime:   validEncTicketSpec(now).startTime,
		endTime:     now.Add(4 * time.Hour),
		renewTill:   validEncTicketSpec(now).renewTill,
	}))
	if err != nil {
		t.Fatal(err)
	}
	if err := ValidateKDCResponse(reply, wrongApp, 0x10203040, TicketPolicy{Now: now}); err == nil {
		t.Fatal("accepted EncASRepPart for a TGS-REP")
	}
}

func TestStrictDERRejectsMalformedLengthsAndIntegers(t *testing.T) {
	cases := []struct {
		name string
		spec kdcReplySpec
		want error
	}{
		{
			name: "non-minimal long-form length",
			spec: kdcReplySpec{pvnoTLV: []byte{tagInteger, 0x81, 0x01, 0x05}},
			want: ErrDER,
		},
		{
			name: "indefinite length",
			spec: kdcReplySpec{pvnoTLV: []byte{tagInteger, 0x80, 0x05, 0x00, 0x00}},
			want: ErrDER,
		},
		{
			name: "leading zero integer",
			spec: kdcReplySpec{pvnoTLV: []byte{tagInteger, 0x02, 0x00, 0x05}},
			want: ErrDER,
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			_, err := ParseASREP(buildKDCReply(t, tc.spec))
			if !errors.Is(err, tc.want) {
				t.Fatalf("error = %v, want %v", err, tc.want)
			}
		})
	}
}

func TestStrictDERRejectsTrailingBytes(t *testing.T) {
	valid := buildKDCReply(t, kdcReplySpec{})
	if _, err := ParseASREP(append(append([]byte(nil), valid...), 0x00)); !errors.Is(err, ErrTrailingData) {
		t.Fatalf("root trailing byte error = %v", err)
	}

	inside := buildKDCReply(t, kdcReplySpec{tail: []byte{0x05, 0x00}})
	if _, err := ParseASREP(inside); !errors.Is(err, ErrTrailingData) {
		t.Fatalf("APPLICATION trailing byte error = %v", err)
	}
}

func TestStrictContextOrderingAndTags(t *testing.T) {
	fields := [][]byte{
		ctx(1, integer(MessageTypeASReply)),
		ctx(0, integer(5)),
		ctx(3, generalString("EXAMPLE.COM")),
		ctx(4, principalDER(PrincipalName{NameType: NameTypePrincipal, NameString: []string{"alice"}})),
		ctx(5, ticketDER("EXAMPLE.COM", PrincipalName{NameType: NameTypeSRV, NameString: []string{"HTTP", "server.example.com"}}, ETypeAES256CTSHMACSHA1)),
		ctx(6, encryptedDataDER(ETypeAES256CTSHMACSHA1, []byte("reply-ciphertext"), true)),
	}
	if _, err := ParseASREP(buildKDCReply(t, kdcReplySpec{fields: fields})); !errors.Is(err, ErrDER) {
		t.Fatalf("reordered tags error = %v", err)
	}

	unknown := append(append([][]byte(nil), buildKDCReplyFields(t)...), ctx(7, integer(1)))
	if _, err := ParseASREP(buildKDCReply(t, kdcReplySpec{fields: unknown})); !errors.Is(err, ErrDER) {
		t.Fatalf("unknown tag error = %v", err)
	}
}

func TestEncTicketPartRejectsTagReorderingAndBadFlags(t *testing.T) {
	now := fixedNow()
	spec := validEncTicketSpec(now)
	flags := ctx(0, bitString32(uint32(spec.flags)))
	key := ctx(1, seq(
		ctx(0, integer(uint64(ETypeAES256CTSHMACSHA1))),
		ctx(1, octets(bytes.Repeat([]byte{0x42}, 32))),
	))
	realm := ctx(2, generalString("EXAMPLE.COM"))
	cname := ctx(3, principalDER(PrincipalName{NameType: NameTypePrincipal, NameString: []string{"alice"}}))
	transited := ctx(4, seq(ctx(0, integer(0)), ctx(1, octets(nil))))
	auth := ctx(5, generalString(FormatKerberosTime(spec.authTime)))
	start := ctx(6, generalString(FormatKerberosTime(*spec.startTime)))
	end := ctx(7, generalString(FormatKerberosTime(spec.endTime)))
	renew := ctx(8, generalString(FormatKerberosTime(*spec.renewTill)))

	reordered := app(ApplicationEncTicketPart, seq(key, flags, realm, cname, transited, auth, start, end, renew))
	if _, err := ParseEncTicketPart(reordered); !errors.Is(err, ErrDER) {
		t.Fatalf("reordered EncTicketPart error = %v", err)
	}

	shortFlags := app(ApplicationEncTicketPart, seq(
		ctx(0, tlv(tagBitString, []byte{0, 0, 0, 0})),
		key, realm, cname, transited, auth, start, end, renew,
	))
	if _, err := ParseEncTicketPart(shortFlags); !errors.Is(err, ErrDER) {
		t.Fatalf("short TicketFlags error = %v", err)
	}

	unknown := app(ApplicationEncTicketPart, seq(flags, key, realm, cname, transited, auth, start, end, renew, ctx(11, integer(1))))
	if _, err := ParseEncTicketPart(unknown); !errors.Is(err, ErrDER) {
		t.Fatalf("unknown EncTicketPart tag error = %v", err)
	}
}

func buildKDCReplyFields(t *testing.T) [][]byte {
	t.Helper()
	return [][]byte{
		ctx(0, integer(5)),
		ctx(1, integer(MessageTypeASReply)),
		ctx(3, generalString("EXAMPLE.COM")),
		ctx(4, principalDER(PrincipalName{NameType: NameTypePrincipal, NameString: []string{"alice"}})),
		ctx(5, ticketDER("EXAMPLE.COM", PrincipalName{NameType: NameTypeSRV, NameString: []string{"HTTP", "server.example.com"}}, ETypeAES256CTSHMACSHA1)),
		ctx(6, encryptedDataDER(ETypeAES256CTSHMACSHA1, []byte("reply-ciphertext"), true)),
	}
}

func TestMessageTypeAndETypeValidation(t *testing.T) {
	_, err := ParseASREP(buildKDCReply(t, kdcReplySpec{messageType: MessageTypeTGSReply}))
	if !errors.Is(err, ErrInvalidMessage) {
		t.Fatalf("AS-REP/TGS msg-type confusion error = %v", err)
	}

	_, err = ParseTGSREP(buildKDCReply(t, kdcReplySpec{application: ApplicationTGSReply, messageType: MessageTypeASReply}))
	if !errors.Is(err, ErrInvalidMessage) {
		t.Fatalf("TGS-REP/AS msg-type confusion error = %v", err)
	}

	_, err = ParseASREP(buildKDCReply(t, kdcReplySpec{etype: 99}))
	if !errors.Is(err, ErrInvalidEType) {
		t.Fatalf("undefined etype error = %v", err)
	}
}

func TestPrincipalStringsRejectControlsAndEmptyComponents(t *testing.T) {
	fields := buildKDCReplyFields(t)
	fields[3] = ctx(4, principalDER(PrincipalName{NameType: NameTypePrincipal, NameString: []string{"ali\x00ce"}}))
	_, err := ParseASREP(buildKDCReply(t, kdcReplySpec{fields: fields}))
	if !errors.Is(err, ErrInvalidPrincipal) && !errors.Is(err, ErrInvalidString) {
		t.Fatalf("control character error = %v", err)
	}

	fields = buildKDCReplyFields(t)
	fields[3] = ctx(4, principalDER(PrincipalName{NameType: NameTypePrincipal, NameString: []string{"alice", ""}}))
	_, err = ParseASREP(buildKDCReply(t, kdcReplySpec{fields: fields}))
	if !errors.Is(err, ErrInvalidPrincipal) {
		t.Fatalf("empty component error = %v", err)
	}

	fields = buildKDCReplyFields(t)
	fields[2] = ctx(3, generalString(""))
	_, err = ParseASREP(buildKDCReply(t, kdcReplySpec{fields: fields}))
	if !errors.Is(err, ErrInvalidPrincipal) {
		t.Fatalf("empty realm error = %v", err)
	}
}

func TestTicketTimePolicy(t *testing.T) {
	now := fixedNow()
	base := validEncTicketSpec(now)
	cases := []struct {
		name   string
		mutate func(*encTicketSpec)
		policy TicketPolicy
	}{
		{
			name: "expired",
			mutate: func(s *encTicketSpec) {
				s.authTime = now.Add(-5 * time.Hour)
				start := now.Add(-5 * time.Hour)
				s.startTime = &start
				s.endTime = now.Add(-4 * time.Hour)
				s.renewTill = nil
			},
		},
		{
			name: "not yet valid",
			mutate: func(s *encTicketSpec) {
				start := now.Add(time.Hour)
				s.startTime = &start
				s.endTime = now.Add(3 * time.Hour)
				s.authTime = now
				s.renewTill = nil
			},
		},
		{
			name: "lifetime exceeds policy",
			mutate: func(s *encTicketSpec) {
				s.endTime = now.Add(6 * time.Hour)
			},
			policy: TicketPolicy{Now: now, MaxTicketLifetime: time.Hour},
		},
		{
			name: "renew-till without renewable flag",
			mutate: func(s *encTicketSpec) {
				s.flags = TicketFlags(0).With(FlagForwardable, true)
			},
		},
		{
			name: "renew-till precedes endtime",
			mutate: func(s *encTicketSpec) {
				bad := now.Add(3 * time.Hour)
				s.renewTill = &bad
			},
		},
		{
			name: "postdated",
			mutate: func(s *encTicketSpec) {
				s.flags = s.flags.With(FlagPostdated, true)
			},
		},
		{
			name: "invalid flag",
			mutate: func(s *encTicketSpec) {
				s.flags = s.flags.With(FlagInvalid, true)
			},
		},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			spec := base
			tc.mutate(&spec)
			ticket, err := ParseEncTicketPart(buildEncTicketPart(t, spec))
			if err != nil {
				t.Fatal(err)
			}
			policy := tc.policy
			if policy.Now.IsZero() {
				policy.Now = now
			}
			if err := ticket.Validate(policy); !errors.Is(err, ErrTicketTime) {
				t.Fatalf("error = %v, want ErrTicketTime", err)
			}
		})
	}
}

func TestClockSkewBoundary(t *testing.T) {
	now := fixedNow()
	spec := validEncTicketSpec(now)
	start := now.Add(200 * time.Second)
	end := now.Add(2 * time.Hour)
	spec.startTime = &start
	spec.endTime = end
	spec.authTime = now
	spec.renewTill = nil
	ticket, err := ParseEncTicketPart(buildEncTicketPart(t, spec))
	if err != nil {
		t.Fatal(err)
	}
	if err := ticket.Validate(TicketPolicy{Now: now}); err != nil {
		t.Fatalf("ticket within skew rejected: %v", err)
	}
	if err := ticket.Validate(TicketPolicy{Now: now, MaxClockSkew: 100 * time.Second}); !errors.Is(err, ErrTicketTime) {
		t.Fatalf("ticket outside tighter skew accepted: %v", err)
	}
}

func TestKerberosTimeStrictFormat(t *testing.T) {
	valid := "20261130040000Z"
	parsed, err := ParseKerberosTime(valid)
	if err != nil || FormatKerberosTime(parsed) != valid {
		t.Fatalf("valid KerberosTime: %v, %q", err, FormatKerberosTime(parsed))
	}
	for _, value := range []string{
		"20261130040000",
		"20261130040000z",
		"20261131040000Z",
		"20260229040000Z",
		"20261301040000Z",
		"20261130046000Z",
		"20261130040060Z",
		"2026113004000Z",
		"2026-11-30T04:00:00Z",
	} {
		if _, err := ParseKerberosTime(value); err == nil {
			t.Errorf("accepted invalid KerberosTime %q", value)
		}
	}
}

func TestErrorMessagesIdentifyKDCComponent(t *testing.T) {
	_, err := ParseASREP(buildKDCReply(t, kdcReplySpec{messageType: MessageTypeTGSReply}))
	if err == nil || !strings.Contains(err.Error(), "msg-type") {
		t.Fatalf("unexpected error: %v", err)
	}
}
