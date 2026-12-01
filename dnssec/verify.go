package dnssec

import (
	"fmt"
	"time"
)

// DSAnchor is a configured trust anchor represented by a DS record and its owner zone.
type DSAnchor struct {
	Owner []byte
	DS    DS
}

// DSAnchorFromRR parses a DS RR into a trust anchor.
func DSAnchorFromRR(rr *RR) (DSAnchor, error) {
	ds, err := ParseDS(rr)
	if err != nil {
		return DSAnchor{}, err
	}
	return DSAnchor{Owner: append([]byte(nil), rr.NameWire...), DS: *ds}, nil
}

// Verifier is an offline, standard-library-only DNSSEC response verifier.
type Verifier struct {
	Anchors            []DSAnchor
	MaxNSEC3Iterations int
	Now                time.Time
	Policy             AlgorithmPolicy
	StrictTTL          bool
}

// NewVerifier creates a fail-closed verifier with modern algorithms, strict TTL
// checks, and the RFC 9276-inspired NSEC3 iteration cap.
func NewVerifier(anchors ...DSAnchor) *Verifier {
	return &Verifier{
		Anchors:            anchors,
		MaxNSEC3Iterations: DefaultMaxNSEC3Iterations,
		Policy:             DefaultAlgorithmPolicy(),
		StrictTTL:          true,
	}
}

// WithNow pins the verification clock for deterministic tests and offline replay.
func (v *Verifier) WithNow(now time.Time) *Verifier {
	v.Now = now
	return v
}

// WithMaxNSEC3Iterations sets the accepted NSEC3 iteration limit.
func (v *Verifier) WithMaxNSEC3Iterations(limit int) *Verifier {
	v.MaxNSEC3Iterations = NormalizeNSEC3IterationLimit(limit)
	return v
}

// WithAlgorithmPolicy replaces the signature algorithm allow-list.
func (v *Verifier) WithAlgorithmPolicy(policy AlgorithmPolicy) *Verifier {
	v.Policy = policy
	return v
}

// WithCacheTolerantTTL allows received TTL values smaller than Original TTL.
func (v *Verifier) WithCacheTolerantTTL() *Verifier {
	v.StrictTTL = false
	return v
}

func (v *Verifier) verificationTime() time.Time {
	if v.Now.IsZero() {
		return time.Now()
	}
	return v.Now
}

type rrsetKey struct {
	owner string
	typ   uint16
	class uint16
}

// AuthenticatedRRset records a successfully verified RRset and its RRSIG.
type AuthenticatedRRset struct {
	SetKey    rrsetKey
	Owner     []byte
	Type      uint16
	Class     uint16
	Records   []*RR
	RRSIGRR   *RR
	RRSIG     *RRSIG
	Key       *DNSKEY
	Signature *SignatureResult
}

// Report is the result of verifying one DNS response.
type Report struct {
	Secure        bool
	Query         Question
	RCode         uint8
	Authenticated []*AuthenticatedRRset
	NSEC3Records  []*NSEC3Record
	AnswerRecords []*RR
	NXDOMAINProof *NXDOMAINProof
	NODATAProof   *NODATAProof
	CNAMERecords  []*RR
}

// VerifyRaw parses and verifies a raw DNS wire response.
func (v *Verifier) VerifyRaw(raw []byte, query *Question) (*Report, error) {
	message, err := ParseMessage(raw)
	if err != nil {
		return nil, err
	}
	return v.VerifyMessage(message, query)
}

// VerifyMessage verifies an already parsed DNS message. A nil query selects the
// first question in the message.
func (v *Verifier) VerifyMessage(m *Message, query *Question) (*Report, error) {
	if v == nil {
		return nil, fmt.Errorf("%w: nil verifier", ErrVerification)
	}
	if m == nil {
		return nil, fmt.Errorf("%w: nil message", ErrVerification)
	}
	if !m.Header.QR {
		return nil, fmt.Errorf("%w: message is not a DNS response", ErrMalformedMessage)
	}
	q, err := selectQuery(m, query)
	if err != nil {
		return nil, err
	}
	report := &Report{Query: q, RCode: m.Header.RCode}

	answerAuthority := answerAuthorityRecords(m)
	groups := groupRRsets(answerAuthority)
	signatures, err := parseMessageRRSIGs(m)
	if err != nil {
		return report, err
	}

	trustedKeys, err := v.validateTrustChain(m, groups, signatures)
	if err != nil {
		return report, err
	}

	authenticated := make(map[rrsetKey]*AuthenticatedRRset)
	for _, signed := range signatures {
		key := rrsetKey{
			owner: string(CanonicalNameWire(signed.rr.NameWire)),
			typ:   signed.sig.TypeCovered,
			class: signed.rr.Class,
		}
		rrset := groups[key]
		keys := trustedKeys[string(signed.sig.SignerWire)]
		auth, verifyErr := v.verifySignedRRset(m, signed, rrset, keys, q.NameWire)
		if verifyErr != nil {
			return report, fmt.Errorf("%w: RRSIG %s type %d key tag %d: %w", ErrVerification,
				NameToPresentation(signed.rr.NameWire), signed.sig.TypeCovered, signed.sig.KeyTag, verifyErr)
		}
		authenticated[key] = auth
		report.Authenticated = append(report.Authenticated, auth)
		if signed.sig.TypeCovered == TypeNSEC3 {
			for _, rr := range rrset {
				nsec3, parseErr := ParseNSEC3(rr)
				if parseErr != nil {
					return report, parseErr
				}
				report.NSEC3Records = append(report.NSEC3Records, nsec3)
			}
		}
	}

	report.AnswerRecords = findAnswerRecords(m, q.NameWire, q.Class, q.Type)
	report.CNAMERecords = findAnswerRecords(m, q.NameWire, q.Class, TypeCNAME)

	if m.Header.RCode == 3 {
		zone := v.selectProofZone(report.NSEC3Records)
		proof, proofErr := VerifyNXDOMAINProof(q.NameWire, zone, report.NSEC3Records, v.MaxNSEC3Iterations)
		if proofErr != nil {
			return report, fmt.Errorf("%w: NXDOMAIN: %w", ErrVerification, proofErr)
		}
		report.NXDOMAINProof = proof
		report.Secure = true
		return report, nil
	}

	if m.Header.RCode != 0 {
		return report, fmt.Errorf("%w: unsupported response RCODE %d", ErrVerification, m.Header.RCode)
	}

	if len(report.AnswerRecords) > 0 {
		key := rrsetKey{owner: string(CanonicalNameWire(q.NameWire)), typ: q.Type, class: q.Class}
		if _, ok := authenticated[key]; !ok {
			return report, fmt.Errorf("%w: answer RRset %s/%d lacks a valid RRSIG", ErrVerification, NameToPresentation(q.NameWire), q.Type)
		}
		report.Secure = true
		return report, nil
	}

	if len(report.CNAMERecords) > 0 {
		cnameKey := rrsetKey{owner: string(CanonicalNameWire(q.NameWire)), typ: TypeCNAME, class: q.Class}
		if _, ok := authenticated[cnameKey]; !ok {
			return report, fmt.Errorf("%w: CNAME RRset at %s lacks a valid RRSIG", ErrVerification, NameToPresentation(q.NameWire))
		}
		if len(report.CNAMERecords) == 1 {
			targetWire, canonicalErr := CanonicalRData(m, report.CNAMERecords[0])
			if canonicalErr == nil {
				if nodata, nodataErr := VerifyNODATAProof(targetWire, q.Type, report.NSEC3Records, v.MaxNSEC3Iterations); nodataErr == nil {
					report.NODATAProof = nodata
					report.Secure = true
					return report, nil
				}
			}
		}
		// The CNAME itself is authenticated; following it is the parser main program's
		// next resolution step. Direct NODATA verification remains available below.
		report.Secure = true
		return report, nil
	}

	proof, proofErr := VerifyNODATAProof(q.NameWire, q.Type, report.NSEC3Records, v.MaxNSEC3Iterations)
	if proofErr != nil {
		return report, fmt.Errorf("%w: NODATA: %w", ErrVerification, proofErr)
	}
	report.NODATAProof = proof
	report.Secure = true
	return report, nil
}

func (v *Verifier) validateTrustChain(m *Message, groups map[rrsetKey][]*RR, signatures []parsedRRSIG) (map[string][]*DNSKEY, error) {
	trusted := make(map[string][]*DNSKEY)
	if len(v.Anchors) == 0 {
		return nil, fmt.Errorf("%w: no DS trust anchors configured", ErrTrustAnchor)
	}
	now := v.verificationTime()
	for anchorIndex := range v.Anchors {
		anchor := v.Anchors[anchorIndex]
		owner := CanonicalNameWire(anchor.Owner)
		if len(owner) == 0 {
			return nil, fmt.Errorf("%w: anchor %d has empty owner", ErrTrustAnchor, anchorIndex)
		}
		if err := CheckAlgorithm(anchor.DS.Algorithm, v.Policy); err != nil {
			return nil, fmt.Errorf("anchor %s: %w", NameToPresentation(owner), err)
		}
		keySetKey := rrsetKey{owner: string(owner), typ: TypeDNSKEY, class: ClassIN}
		keyRRs := groups[keySetKey]
		if len(keyRRs) == 0 {
			return nil, fmt.Errorf("%w: no DNSKEY RRset at anchor owner %s", ErrTrustAnchor, NameToPresentation(owner))
		}

		parsedKeys := make([]*DNSKEY, 0, len(keyRRs))
		var anchorKey *DNSKEY
		for _, keyRR := range keyRRs {
			key, err := ParseDNSKEY(keyRR)
			if err != nil {
				return nil, err
			}
			parsedKeys = append(parsedKeys, key)
			if anchor.DS.MatchesDNSKEY(key, keyRR) {
				anchorKey = key
			}
		}
		if anchorKey == nil {
			return nil, fmt.Errorf("%w: DS tag %d alg %d digest does not match any DNSKEY at %s",
				ErrTrustAnchor, anchor.DS.KeyTag, anchor.DS.Algorithm, NameToPresentation(owner))
		}

		var chainErr error
		chainValid := false
		for _, signed := range signatures {
			if signed.sig.TypeCovered != TypeDNSKEY {
				continue
			}
			if !EqualCanonicalName(signed.rr.NameWire, owner) {
				continue
			}
			_, err := VerifyRRSIGOptions(m, signed.rr, signed.sig, keyRRs, anchorKey, SignatureVerificationOptions{
				Now:       now,
				StrictTTL: v.StrictTTL,
				Policy:    v.Policy,
			})
			if err == nil {
				chainValid = true
				break
			}
			chainErr = err
		}
		if !chainValid {
			if chainErr == nil {
				chainErr = fmt.Errorf("no RRSIG covering DNSKEY RRset")
			}
			return nil, fmt.Errorf("%w: DS -> DNSKEY -> RRSIG at %s: %v", ErrTrustAnchor, NameToPresentation(owner), chainErr)
		}
		trusted[string(owner)] = parsedKeys
	}
	return trusted, nil
}

func (v *Verifier) verifySignedRRset(m *Message, signed parsedRRSIG, rrset []*RR, keys []*DNSKEY, queryName []byte) (*AuthenticatedRRset, error) {
	if len(rrset) == 0 {
		return nil, fmt.Errorf("covered RRset is absent")
	}
	if len(keys) == 0 {
		return nil, fmt.Errorf("no validated DNSKEY for signer %s", signed.sig.SignerName)
	}
	var lastErr error
	for _, key := range keys {
		result, err := VerifyRRSIGOptions(m, signed.rr, signed.sig, rrset, key, SignatureVerificationOptions{
			Now:       v.verificationTime(),
			StrictTTL: v.StrictTTL,
			Policy:    v.Policy,
			QueryName: queryName,
		})
		if err == nil {
			return &AuthenticatedRRset{
				SetKey: rrsetKey{
					owner: string(CanonicalNameWire(signed.rr.NameWire)),
					typ:   signed.sig.TypeCovered,
					class: signed.rr.Class,
				},
				Owner:     append([]byte(nil), rrset[0].NameWire...),
				Type:      signed.sig.TypeCovered,
				Class:     signed.rr.Class,
				Records:   rrset,
				RRSIGRR:   signed.rr,
				RRSIG:     signed.sig,
				Key:       key,
				Signature: result,
			}, nil
		}
		lastErr = err
	}
	return nil, lastErr
}

func (v *Verifier) selectProofZone(nsec3s []*NSEC3Record) []byte {
	if len(v.Anchors) > 0 && len(v.Anchors[0].Owner) > 0 {
		return CanonicalNameWire(v.Anchors[0].Owner)
	}
	for _, record := range nsec3s {
		if len(record.ZoneWire) > 0 {
			return append([]byte(nil), record.ZoneWire...)
		}
	}
	return nil
}

type parsedRRSIG struct {
	rr  *RR
	sig *RRSIG
}

func parseMessageRRSIGs(m *Message) ([]parsedRRSIG, error) {
	var parsed []parsedRRSIG
	sections := [][]RR{m.Answer, m.Authority}
	for _, section := range sections {
		for index := range section {
			rr := &section[index]
			if rr.Type != TypeRRSIG {
				continue
			}
			sig, err := m.ParseRRSIG(rr)
			if err != nil {
				return nil, err
			}
			parsed = append(parsed, parsedRRSIG{rr: rr, sig: sig})
		}
	}
	return parsed, nil
}

func answerAuthorityRecords(m *Message) []*RR {
	records := make([]*RR, 0, len(m.Answer)+len(m.Authority))
	for index := range m.Answer {
		records = append(records, &m.Answer[index])
	}
	for index := range m.Authority {
		records = append(records, &m.Authority[index])
	}
	return records
}

func groupRRsets(records []*RR) map[rrsetKey][]*RR {
	groups := make(map[rrsetKey][]*RR)
	for _, rr := range records {
		key := rrsetKey{owner: string(CanonicalNameWire(rr.NameWire)), typ: rr.Type, class: rr.Class}
		groups[key] = append(groups[key], rr)
	}
	return groups
}

func selectQuery(m *Message, query *Question) (Question, error) {
	if query != nil {
		if len(query.NameWire) == 0 && query.Name != "" {
			wire, err := EncodeName(query.Name)
			if err != nil {
				return Question{}, err
			}
			query.NameWire = wire
		}
		if len(query.NameWire) == 0 {
			return Question{}, fmt.Errorf("%w: query has no name", ErrMalformedMessage)
		}
		if query.Class == 0 {
			query.Class = ClassIN
		}
		return *query, nil
	}
	if len(m.Questions) == 0 {
		return Question{}, fmt.Errorf("%w: message has no question", ErrMalformedMessage)
	}
	return m.Questions[0], nil
}

func findAnswerRecords(m *Message, name []byte, class uint16, qtype uint16) []*RR {
	var matched []*RR
	for index := range m.Answer {
		rr := &m.Answer[index]
		if rr.Type != qtype || rr.Class != class {
			continue
		}
		if EqualCanonicalName(rr.NameWire, name) {
			matched = append(matched, rr)
		}
	}
	return matched
}
