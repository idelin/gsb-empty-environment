package pac

import (
	"errors"
	"time"
)

// KeySet holds the long-term keys used by the two PAC signature chains.
//
// ServiceKey is the key the KDC shares with the target service (the key that
// protects the ST ciphertext as well); it verifies PAC_SERVER_CHECKSUM (6).
// KDCKey is the KDC/krbtgt long-term key; it verifies
// PAC_PRIVSVR_CHECKSUM (7) over the server signature value.
//
// For HMAC-SHA1-96-AES128 the keys are 16 bytes; for AES256 they are 32
// bytes. For RC4-HMAC-MD5 they are the 16-byte NT hash.
type KeySet struct {
	ServiceKey []byte
	KDCKey     []byte
}

// TicketContext is the out-of-band ticket metadata the PAC is bound against.
type TicketContext struct {
	// CName is the ticket client principal name exactly as carried in the
	// Kerberos cname (sAMAccountName, including a trailing '$' for machine
	// accounts such as "DC01$").
	CName string
	// AuthTime is the ticket authtime (KerberosTime, seconds precision),
	// compared against PAC_CLIENT_INFO.ClientId with the configured skew.
	AuthTime time.Time
	// ExpectedSID is the policy/directory-resolved SID of the principal the
	// ticket is allowed to act as. It is the authoritative NoPac binding and
	// must equal both the LOGON_INFO principal SID (LogonDomainId+UserId) and
	// PAC_REQUESTOR_SID.
	ExpectedSID *SID
}

// Policy configures the strict release gate.
type Policy struct {
	// SIDFilter is the cross-domain filter for ExtraSids/ResourceGroupIds.
	// Nil uses DefaultSIDFilterPolicy.
	SIDFilter *SIDFilterPolicy
	// RequireRequestorSID makes buffer type 17 mandatory (default true).
	RequireRequestorSID bool
	// MaxTimeSkew is the allowed absolute difference between PAC_CLIENT_INFO
	// ClientId and TicketContext.AuthTime. Zero defaults to 5 minutes.
	MaxTimeSkew time.Duration
}

// DefaultPolicy returns the strict gate policy.
func DefaultPolicy() *Policy {
	return &Policy{
		SIDFilter:           DefaultSIDFilterPolicy(),
		RequireRequestorSID: true,
		MaxTimeSkew:         5 * time.Minute,
	}
}

// Report is the decoded and verified PAC verdict returned by Verify on success.
type Report struct {
	PAC               *PAC
	Logon             *LogonInfo
	Client            *ClientInfo
	Attributes        *AttributesInfo
	RequestorSID      *SID
	SubjectSID        *SID
	ServerSigType     uint32
	KDCSigType        uint32
	ServerSigValid    bool
	KDCSigValid       bool
	ExtraDecisions    []SIDDecision
	ResourceDecisions []SIDDecision
}

// SignatureCheck is the result of the two-step cryptographic chain.
type SignatureCheck struct {
	PAC               *PAC
	ServerSignature   []byte
	KDCSignature      []byte
	ServerSigType     uint32
	KDCSigType        uint32
	ServerSignatureOK bool
	KDCSignatureOK    bool
}

// VerifySignatures runs only the MS-PAC double-signature chain:
//
//  1. Clone the PAC, zero the Signature fields of BOTH checksum buffers, and
//     verify PAC_SERVER_CHECKSUM over the complete PAC with the service key.
//  2. Verify PAC_PRIVSVR_CHECKSUM over the original PAC_SERVER_CHECKSUM
//     Signature value with the KDC key.
//
// It returns an error wrapping ErrServerSignature or ErrKDCSignature. The
// ordering guarantees that a KDC-signature failure means the service
// signature itself validated (the Silver Ticket situation).
func VerifySignatures(rawPAC []byte, keys KeySet) (*SignatureCheck, error) {
	parsed, err := Parse(rawPAC)
	if err != nil {
		return nil, err
	}
	serverBuffer, ok := parsed.Buffer(TypeServerChecksum)
	if !ok {
		return nil, newViolation("MISSING_SERVER_CHECKSUM", ErrMissingBuffer,
			"PAC_SERVER_CHECKSUM (type %d) is absent", TypeServerChecksum)
	}
	kdcBuffer, ok := parsed.Buffer(TypePrivSvrChecksum)
	if !ok {
		return nil, newViolation("MISSING_PRIVSVR_CHECKSUM", ErrMissingBuffer,
			"PAC_PRIVSVR_CHECKSUM (type %d) is absent", TypePrivSvrChecksum)
	}

	serverSig, err := DecodeSignatureData(serverBuffer.Data)
	if err != nil {
		return nil, err
	}
	kdcSig, err := DecodeSignatureData(kdcBuffer.Data)
	if err != nil {
		return nil, err
	}

	// Step 1: service signature over the entire PAC with both signature tags
	// zeroed (MS-PAC "Server Signature").
	zeroed := make([]byte, len(rawPAC))
	copy(zeroed, rawPAC)
	zeroSignatureField(zeroed, serverBuffer)
	zeroSignatureField(zeroed, kdcBuffer)

	calculatedServer, err := ChecksumForType(serverSig.Type, keys.ServiceKey, zeroed)
	if err != nil {
		return nil, newViolation("SERVER_CHECKSUM_CRYPTO", err, "service checksum computation failed")
	}
	serverOK := ConstantTimeEqual(calculatedServer, serverSig.Signature)
	if !serverOK {
		return &SignatureCheck{
				PAC: parsed, ServerSignature: serverSig.Signature, KDCSignature: kdcSig.Signature,
				ServerSigType: serverSig.Type, KDCSigType: kdcSig.Type,
			}, newViolation("SERVER_SIGNATURE_INVALID", ErrServerSignature,
				"service key does not authenticate the complete PAC (tag mismatch)")
	}

	// Step 2: KDC signature covers the Server Signature field VALUE only
	// (MS-PAC "KDC Signature"), keyed with the KDC/krbtgt key.
	calculatedKDC, err := ChecksumForType(kdcSig.Type, keys.KDCKey, serverSig.Signature)
	if err != nil {
		return nil, newViolation("KDC_CHECKSUM_CRYPTO", err, "KDC checksum computation failed")
	}
	kdcOK := ConstantTimeEqual(calculatedKDC, kdcSig.Signature)
	if !kdcOK {
		return &SignatureCheck{
				PAC: parsed, ServerSignature: serverSig.Signature, KDCSignature: kdcSig.Signature,
				ServerSigType: serverSig.Type, KDCSigType: kdcSig.Type, ServerSignatureOK: true,
			}, newViolation("KDC_SIGNATURE_INVALID", ErrKDCSignature,
				"KDC/krbtgt signature over the server signature is invalid; a service-key-only forgery (Silver Ticket) is blocked")
	}

	return &SignatureCheck{
		PAC:               parsed,
		ServerSignature:   serverSig.Signature,
		KDCSignature:      kdcSig.Signature,
		ServerSigType:     serverSig.Type,
		KDCSigType:        kdcSig.Type,
		ServerSignatureOK: true,
		KDCSignatureOK:    true,
	}, nil
}

// Verify is the full release-gate check used by the audit service / Kerberos
// proxy. It performs structural parsing, the double-signature chain, PAC
// client/requestor binding to the ticket context, and cross-domain SID
// filtering. A non-nil error is a rejection; the wrapped sentinel classifies
// the cause.
func Verify(rawPAC []byte, keys KeySet, ticket TicketContext, policy *Policy) (*Report, error) {
	if policy == nil {
		policy = DefaultPolicy()
	}
	if policy.SIDFilter == nil {
		policy.SIDFilter = DefaultSIDFilterPolicy()
	}
	skew := policy.MaxTimeSkew
	if skew <= 0 {
		skew = 5 * time.Minute
	}

	// Crypto chain first: everything downstream rests on authenticated bytes.
	sigCheck, err := VerifySignatures(rawPAC, keys)
	if err != nil {
		return nil, err
	}
	parsed := sigCheck.PAC

	logonBuffer, ok := parsed.Buffer(TypeLogonInfo)
	if !ok {
		return nil, newViolation("MISSING_LOGON_INFO", ErrMissingBuffer,
			"LOGON_INFO (type %d) is absent", TypeLogonInfo)
	}
	clientBuffer, ok := parsed.Buffer(TypeClientInfo)
	if !ok {
		return nil, newViolation("MISSING_CLIENT_INFO", ErrMissingBuffer,
			"PAC_CLIENT_INFO (type %d) is absent", TypeClientInfo)
	}
	requestorBuffer, hasRequestor := parsed.Buffer(TypeRequestorSID)
	if policy.RequireRequestorSID && !hasRequestor {
		return nil, newViolation("MISSING_REQUESTOR_SID", ErrMissingBuffer,
			"PAC_REQUESTOR_SID (type %d) is required for principal binding", TypeRequestorSID)
	}

	logon, err := DecodeLogonInfo(logonBuffer.Data)
	if err != nil {
		return nil, err
	}
	client, err := DecodeClientInfo(clientBuffer.Data)
	if err != nil {
		return nil, err
	}

	var attributes *AttributesInfo
	if attributesBuffer, ok := parsed.Buffer(TypeAttributesInfo); ok {
		attributes, err = DecodeAttributesInfo(attributesBuffer.Data)
		if err != nil {
			return nil, err
		}
	}

	var requestorSID *SID
	if hasRequestor {
		requestorSID, err = ParseSID(requestorBuffer.Data)
		if err != nil {
			return nil, newViolation("BAD_REQUESTOR_SID", ErrSID, "%v", err)
		}
	}

	if logon.LogonDomainID == nil {
		return nil, newViolation("MISSING_LOGON_DOMAIN_SID", ErrLogonInfo,
			"KERB_VALIDATION_INFO.LogonDomainId is absent")
	}
	subjectSID := SIDFromDomainRID(logon.LogonDomainID, logon.UserID)

	// ---- Principal binding (NoPac / same-name machine account) ----

	// PAC_CLIENT_INFO.Name is populated from cname by the KDC ([MS-KILE]
	// 3.3.5.6.4.2); require an exact match. Trailing '$' for machine accounts
	// is significant and must not be normalized away.
	if client.Name != ticket.CName {
		return nil, newViolation("CNAME_MISMATCH", ErrPrincipalBind,
			"PAC_CLIENT_INFO.Name %q does not match ticket cname %q", client.Name, ticket.CName)
	}

	// ClientId is the initial TGT authentication time; bind it to authtime.
	if !ticket.AuthTime.IsZero() {
		delta := client.ClientTime.Sub(ticket.AuthTime)
		if delta < -skew || delta > skew {
			return nil, newViolation("AUTHTIME_MISMATCH", ErrAuthTimeBind,
				"PAC_CLIENT_INFO.ClientId %s differs from ticket authtime %s beyond skew %s",
				client.ClientTime.Format(time.RFC3339Nano), ticket.AuthTime.Format(time.RFC3339Nano), skew)
		}
	}

	// PAC_REQUESTOR_SID must agree with the LOGON_INFO principal SID.
	if requestorSID != nil && !requestorSID.Equal(subjectSID) {
		return nil, newViolation("REQUESTOR_SID_MISMATCH", ErrPrincipalBind,
			"PAC_REQUESTOR_SID %s does not match LOGON_INFO principal SID %s",
			requestorSID.String(), subjectSID.String())
	}

	// Policy/directory-resolved principal SID is the authoritative NoPac gate.
	if ticket.ExpectedSID != nil {
		if !ticket.ExpectedSID.Equal(subjectSID) {
			return nil, newViolation("EXPECTED_SID_MISMATCH", ErrPrincipalBind,
				"PAC principal SID %s is not the policy-required subject SID %s",
				subjectSID.String(), ticket.ExpectedSID.String())
		}
		if requestorSID != nil && !ticket.ExpectedSID.Equal(requestorSID) {
			return nil, newViolation("EXPECTED_REQUESTOR_SID_MISMATCH", ErrPrincipalBind,
				"PAC_REQUESTOR_SID %s is not the policy-required subject SID %s",
				requestorSID.String(), ticket.ExpectedSID.String())
		}
	}

	// ---- Cross-domain SID filtering ----

	// The PAC's own logon domain and requestor domain are implicitly trusted
	// prefixes (the KDC that signed the PAC is authoritative for them). The
	// domain SID itself (e.g. S-1-5-21-A-B-C) is the prefix of every group SID
	// in that domain (S-1-5-21-A-B-C-RID), so its full string is trusted.
	filter := policy.SIDFilter
	filter.TrustPrefix(logon.LogonDomainID.String())
	if requestorSID != nil {
		filter.TrustPrefix(requestorSID.DomainPrefix())
	}

	extraDecisions, err := checkAll(filter, SIDSourceExtra, logon.ExtraSids)
	if err != nil {
		return nil, newViolation("EXTRA_SID_FILTERED",
			errors.Join(ErrSIDFilter, err), "%v", err)
	}
	resourceDecisions, err := checkResourceRIDs(filter, logon.ResourceGroupDomainSID, logon.ResourceGroupIDs)
	if err != nil {
		return nil, newViolation("RESOURCE_SID_FILTERED",
			errors.Join(ErrSIDFilter, err), "%v", err)
	}

	return &Report{
		PAC:               parsed,
		Logon:             logon,
		Client:            client,
		Attributes:        attributes,
		RequestorSID:      requestorSID,
		SubjectSID:        subjectSID,
		ServerSigType:     sigCheck.ServerSigType,
		KDCSigType:        sigCheck.KDCSigType,
		ServerSigValid:    true,
		KDCSigValid:       true,
		ExtraDecisions:    extraDecisions,
		ResourceDecisions: resourceDecisions,
	}, nil
}
