package bgpsec

import (
	"crypto/ecdsa"
	"crypto/sha256"
)

// KeyStore resolves BGPsec router public keys by the 20-octet SKI carried in
// each Signature_Segment. In a deployment this is backed by the validated RPKI
// router certificate set (RFC 8209); the package itself stays stdlib-only.
type KeyStore interface {
	LookupBGPsecKey(ski [SKILength]byte) (*ecdsa.PublicKey, bool)
}

// KeyResolver is a function adapter for KeyStore.
type KeyResolver func(ski [SKILength]byte) (*ecdsa.PublicKey, bool)

// LookupBGPsecKey implements KeyStore.
func (f KeyResolver) LookupBGPsecKey(ski [SKILength]byte) (*ecdsa.PublicKey, bool) {
	return f(ski)
}

// MemoryKeyStore is an in-memory SKI -> P-256 public key map.
type MemoryKeyStore map[[SKILength]byte]*ecdsa.PublicKey

// LookupBGPsecKey implements KeyStore.
func (m MemoryKeyStore) LookupBGPsecKey(ski [SKILength]byte) (*ecdsa.PublicKey, bool) {
	k, ok := m[ski]
	return k, ok
}

// Put registers a public key and returns its SKI.
func (m *MemoryKeyStore) Put(pub *ecdsa.PublicKey) ([SKILength]byte, error) {
	ski, err := SKIFromPublicKey(pub)
	if err != nil {
		return [SKILength]byte{}, err
	}
	(*m)[ski] = pub
	return ski, nil
}

// Options configures the joint BGPsec + ROA verification pipeline.
type Options struct {
	// LocalASN is the AS number of the daemon/router receiving the UPDATE.
	// It is the Target AS for Signature Segment 0 and the loop-detection
	// anchor. Required for BGPsec verification.
	LocalASN uint32
	// PeerASN is the immediate BGP peer AS from which the raw frame arrived.
	PeerASN uint32

	// Strict enables the hardening policy: downgrade detection against known
	// BGPsec peers and strict handling of reserved flag bits.
	Strict bool

	// Keys resolves SKI values to ECDSA P-256 public keys.
	Keys KeyStore
	// ROAs is the validated RPKI ROA set. Optional.
	ROAs *ROATable
	// ROAAdvisory makes ROA validation report-only: Invalid/NotFound verdicts
	// are attached to the Report but do not reject the UPDATE. By default, when
	// a ROA table is attached, an Invalid verdict rejects the route (the
	// pre-RIB gate blocks prefix/sub-prefix hijacks and origin mismatches).
	ROAAdvisory bool
	// RejectROANotFound additionally rejects ROA NotFound (strict RPKI
	// policy), independent of ROAAdvisory only when enforcement is active.
	RejectROANotFound bool

	// KnownBGPSECPeers lists peer ASNs that are known to speak BGPsec. When
	// Strict is true, an unsigned AS_PATH route from one of these peers is
	// treated as a BGPsec stripping/downgrade attack.
	KnownBGPSECPeers map[uint32]bool
	// ZeroPCountAllowedASNs lists segment ASNs (typically authorized route
	// servers / migration hops) permitted to carry pCount == 0.
	ZeroPCountAllowedASNs map[uint32]bool
	// PeerInConfederation indicates the receiving peer is inside the local
	// AS confederation, which permits Confed_Segment flags.
	PeerInConfederation bool
}

// HopReport is the per-signature verification outcome.
type HopReport struct {
	BlockIndex     int
	Index          int
	TargetASN      uint32
	AlgoSuiteID    uint8
	SKI            [SKILength]byte
	KeyFound       bool
	KeyP256        bool
	SignatureValid bool
	ToBeSigned     []byte
}

// Report is the full inspection/verification result.
type Report struct {
	Update     *Update
	BGPsec     *BGPsecPath
	Prefix     Prefix
	OriginASN  uint32
	Hops       []HopReport
	ROA        ROAVerdict
	ROAChecked bool
	Accepted   bool
	Code       RejectCode
	Reason     string
}

// VerifyRaw parses and verifies a raw BGP UPDATE frame. On rejection it returns
// a non-nil *Report (with partial hop details where available) and a
// *RejectError carrying the stable RejectCode.
func VerifyRaw(raw []byte, opt Options) (*Report, error) {
	u, err := ParseUpdate(raw)
	if err != nil {
		return &Report{Update: u, Accepted: false, Code: CodeFromError(err), Reason: err.Error()}, err
	}
	return Verify(u, opt)
}

// Verify runs the joint validation pipeline over a parsed Update.
func Verify(u *Update, opt Options) (*Report, error) {
	r := &Report{Update: u}
	if u == nil {
		return reject(r, CodeParseUpdate, "nil UPDATE")
	}

	// Rule 1: RFC 8205 forbids carrying AS_PATH and BGPsec_Path together.
	if u.HasBGPsec && u.HasASPath {
		return reject(r, CodeMixedPath, "UPDATE carries both AS_PATH (type 2) and BGPsec_Path (type 33)")
	}

	if !u.HasBGPsec {
		return verifyPlainRoute(r, u, opt)
	}
	return verifyBGPsecRoute(r, u, opt)
}

func verifyPlainRoute(r *Report, u *Update, opt Options) (*Report, error) {
	hasRouteContent := len(u.Announced) > 0 || u.HasASPath

	// Strict downgrade detection: a known BGPsec peer must not send an
	// unsigned legacy AS_PATH route (BGPsec_Path was stripped).
	if opt.Strict && opt.PeerASN != 0 && opt.KnownBGPSECPeers[opt.PeerASN] && hasRouteContent {
		return reject(r, CodeDowngrade,
			"peer AS %d is a known BGPsec speaker but the UPDATE lacks BGPsec_Path and carries an unsigned AS_PATH/ NLRI (signature stripping downgrade)",
			opt.PeerASN)
	}

	if opt.ROAs != nil && len(u.Announced) > 0 {
		origin := uint32(0)
		if u.ASPath != nil {
			origin = u.ASPath.Origin()
		}
		r.Prefix = u.Announced[0]
		r.OriginASN = origin
		r.ROA = opt.ROAs.Check(r.Prefix, origin)
		r.ROAChecked = true
		if !opt.ROAAdvisory && r.ROA.State == ROAInvalid {
			return reject(r, CodeROAInvalid, "%s", r.ROA.Reason)
		}
		if !opt.ROAAdvisory && opt.RejectROANotFound && r.ROA.State == ROANotFound {
			return reject(r, CodeROAInvalid, "strict RPKI policy: %s", r.ROA.Reason)
		}
	}
	r.Accepted = true
	return r, nil
}

func verifyBGPsecRoute(r *Report, u *Update, opt Options) (*Report, error) {
	bp := u.BGPsec
	r.BGPsec = bp

	if opt.LocalASN == 0 {
		return reject(r, CodeConfig, "Options.LocalASN is required to build per-hop to_be_signed bytes")
	}
	if opt.Keys == nil {
		return reject(r, CodeConfig, "Options.Keys is required to verify BGPsec signatures")
	}
	if len(u.Announced) != 1 {
		return reject(r, CodeNoPrefix, "BGPsec UPDATE must carry exactly one NLRI prefix, found %d", len(u.Announced))
	}
	prefix := u.Announced[0]
	r.Prefix = prefix
	originASN := bp.Segments[len(bp.Segments)-1].ASN
	r.OriginASN = originASN

	// Structural policy checks on Secure_Path segments.
	for i, seg := range bp.Segments {
		if seg.Flags&^SegFlagConfedSegment != 0 {
			return rejectHop(r, CodeInvalidFlags, i,
				"segment %d (AS %d) carries unassigned Flags bits 0x%02x (sender MUST zero them)", i, seg.ASN, seg.Flags)
		}
		if seg.Flags&SegFlagConfedSegment != 0 && !opt.PeerInConfederation {
			return rejectHop(r, CodeConfedFlag, i,
				"Confed_Segment flag set on segment AS %d but the receiving peer is outside the AS confederation", seg.ASN)
		}
	}

	// pCount == 0 is only legitimate for authorized route-server / migration
	// hops; RFC 8205 validation checks the most-recently added segment (wire
	// index 0, the immediate sender).
	first := bp.Segments[0]
	if first.PCount == 0 && !opt.ZeroPCountAllowedASNs[first.ASN] {
		return rejectHop(r, CodeZeroPCount, 0,
			"most-recent Secure_Path segment AS %d has pCount=0 from a non-authorized route-server hop", first.ASN)
	}

	// AS loop detection: the path must not revisit an ASN and must not already
	// contain the receiving router's own AS.
	seen := make(map[uint32]int, len(bp.Segments))
	for i, seg := range bp.Segments {
		if seg.ASN == opt.LocalASN {
			return rejectHop(r, CodeASLoop, i,
				"Secure_Path contains local AS %d at segment %d (route loops back to this router)", opt.LocalASN, i)
		}
		if prev, ok := seen[seg.ASN]; ok {
			return rejectHop(r, CodeASLoop, i,
				"AS %d appears in Secure_Path segments %d and %d (AS loop / path shortening abuse)", seg.ASN, prev, i)
		}
		seen[seg.ASN] = i
	}

	// Joint RPKI ROA validation against the cryptographically secured origin.
	if opt.ROAs != nil {
		r.ROA = opt.ROAs.Check(prefix, originASN)
		r.ROAChecked = true
		if !opt.ROAAdvisory && r.ROA.State == ROAInvalid {
			return reject(r, CodeROAInvalid, "%s (origin AS %d)", r.ROA.Reason, originASN)
		}
		if !opt.ROAAdvisory && opt.RejectROANotFound && r.ROA.State == ROANotFound {
			return reject(r, CodeROAInvalid, "strict RPKI policy: %s", r.ROA.Reason)
		}
	}

	// Hop-by-hop signature verification across every Signature_Block.
	for blockIdx, block := range bp.Blocks {
		if block.AlgoID != AlgoSuiteECDSAP256SHA256 {
			return reject(r, CodeUnknownAlgo, "Signature_Block %d uses Algorithm Suite Identifier %d; only suite 1 (ECDSA P-256 + SHA-256) is supported", blockIdx, block.AlgoID)
		}
		if len(block.Segments) != len(bp.Segments) {
			return rejectHop(r, CodeCountMismatch, -1,
				"block %d has %d signature segments for %d Secure_Path segments", blockIdx, len(block.Segments), len(bp.Segments))
		}
		for i, sig := range block.Segments {
			targetASN := opt.LocalASN
			if i > 0 {
				// Hop i signed toward the AS of the preceding (closer to
				// receiver) wire segment.
				targetASN = bp.Segments[i-1].ASN
			}
			covered := bp.Segments[i:]
			tbs := BuildToBeSigned(targetASN, covered, block.AlgoID, prefix)
			hr := HopReport{
				BlockIndex:  blockIdx,
				Index:       i,
				TargetASN:   targetASN,
				AlgoSuiteID: block.AlgoID,
				SKI:         sig.SKI,
				ToBeSigned:  tbs,
			}
			pub, ok := opt.Keys.LookupBGPsecKey(sig.SKI)
			if !ok || pub == nil {
				r.Hops = append(r.Hops, hr)
				return rejectHop(r, CodeNoKey, i, "no registered P-256 key for SKI %x (block %d)", sig.SKI, blockIdx)
			}
			hr.KeyFound = true
			hr.KeyP256 = IsP256(pub)
			digest := sha256.Sum256(tbs)
			valid := ecdsa.VerifyASN1(pub, digest[:], sig.Signature)
			hr.SignatureValid = valid
			r.Hops = append(r.Hops, hr)
			if !valid {
				return rejectHop(r, CodeBadSignature, i,
					"ECDSA P-256 signature verification failed for hop %d (signer AS %d, target AS %d, block %d)",
					i, bp.Segments[i].ASN, targetASN, blockIdx)
			}
		}
	}

	r.Accepted = true
	return r, nil
}

func reject(r *Report, code RejectCode, format string, args ...any) (*Report, error) {
	re := rejectf(code, format, args...)
	r.Accepted = false
	r.Code = code
	r.Reason = re.Err.Error()
	return r, re
}

func rejectHop(r *Report, code RejectCode, hop int, format string, args ...any) (*Report, error) {
	re := rejectHopf(code, hop, format, args...)
	r.Accepted = false
	r.Code = code
	r.Reason = re.Err.Error()
	return r, re
}
