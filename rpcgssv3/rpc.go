package rpcgssv3

import (
	"fmt"
)

// ONC RPC / RPCSEC_GSS wire constants (RFC 5531, RFC 2203, RFC 7861).
const (
	// RPCFlavorRPCSEC_GSS is AUTH_RPCSEC_GSS, the only credential flavor the
	// v3 verification gateway accepts.
	RPCFlavorRPCSEC_GSS uint32 = 6

	// RPCMsgCall is the rpc_msg discriminant for a CALL.
	RPCMsgCall uint32 = 0

	// RPCVersion2 is the only ONC RPC version supported.
	RPCVersion2 uint32 = 2

	// GSSCredVersion3 is the rpc_gss_cred_t.version value for RPCSEC_GSSv3.
	GSSCredVersion3 uint32 = 3

	// MaxSeq is the RFC 2203 upper bound for sequence numbers; any
	// seq_num strictly greater than MaxSeq is illegal.
	MaxSeq uint32 = 0x80000000
)

// GSSProc is the rpc_gss_proc discriminant carried in rpc_gss_cred_t.
type GSSProc uint32

// RPCSEC_GSS / RPCSEC_GSSv3 procedure values.
const (
	GSSProcData         GSSProc = 0
	GSSProcInit         GSSProc = 1
	GSSProcContinueInit GSSProc = 2
	GSSProcDestroy      GSSProc = 3
	GSSProcCreate       GSSProc = 4 // RFC 7861 RPCSEC_GSS3_CREATE
	GSSProcList         GSSProc = 5 // RFC 7861 LIST
)

// Valid reports whether p is a known rpc_gss_proc.
func (p GSSProc) Valid() bool {
	switch p {
	case GSSProcData, GSSProcInit, GSSProcContinueInit, GSSProcDestroy,
		GSSProcCreate, GSSProcList:
		return true
	default:
		return false
	}
}

// String returns the symbolic procedure name.
func (p GSSProc) String() string {
	switch p {
	case GSSProcData:
		return "DATA"
	case GSSProcInit:
		return "INIT"
	case GSSProcContinueInit:
		return "CONTINUE_INIT"
	case GSSProcDestroy:
		return "DESTROY"
	case GSSProcCreate:
		return "CREATE"
	case GSSProcList:
		return "LIST"
	default:
		return fmt.Sprintf("UNKNOWN(%d)", uint32(p))
	}
}

// Service is the rpc_gss_svc security service level. The numeric ordering
// matches strength: NONE < INTEGRITY < PRIVACY, so Rank supports downgrade
// comparisons.
type Service uint32

// RPCSEC_GSS service values.
const (
	ServiceNone      Service = 1 // RPC_GSS_SVC_NONE
	ServiceIntegrity Service = 2 // RPC_GSS_SVC_INTEGRITY
	ServicePrivacy   Service = 3 // RPC_GSS_SVC_PRIVACY
)

// Valid reports whether s is a known service level.
func (s Service) Valid() bool {
	switch s {
	case ServiceNone, ServiceIntegrity, ServicePrivacy:
		return true
	default:
		return false
	}
}

// Rank returns the monotonic protection rank (1..3).
func (s Service) Rank() int { return int(s) }

// String returns the symbolic service name.
func (s Service) String() string {
	switch s {
	case ServiceNone:
		return "NONE"
	case ServiceIntegrity:
		return "INTEGRITY"
	case ServicePrivacy:
		return "PRIVACY"
	default:
		return fmt.Sprintf("UNKNOWN(%d)", uint32(s))
	}
}

func maxService(a, b Service) Service {
	if a.Rank() >= b.Rank() {
		return a
	}
	return b
}

// Limits caps variable-length XDR fields while decoding. Zero fields are
// replaced by DefaultLimits.
type Limits struct {
	MaxAuthBody        int
	MaxHandleBytes     int
	MaxCreateArgsBytes int
	MaxCBindingBytes   int
	MaxLabelBytes      int
	MaxListNameBytes   int
	MaxPrivilegeBytes  int
	MaxPrincipalBytes  int
	MaxProofBytes      int
	MaxAssertions      int
}

// DefaultLimits returns conservative field maxima for the gateway.
func DefaultLimits() Limits {
	return Limits{
		MaxAuthBody:        1 << 20,
		MaxHandleBytes:     1024,
		MaxCreateArgsBytes: 1 << 20,
		MaxCBindingBytes:   4096,
		MaxLabelBytes:      4096,
		MaxListNameBytes:   256,
		MaxPrivilegeBytes:  4096,
		MaxPrincipalBytes:  512,
		MaxProofBytes:      4096,
		MaxAssertions:      32,
	}
}

func (l Limits) withDefaults() Limits {
	d := DefaultLimits()
	if l.MaxAuthBody <= 0 {
		l.MaxAuthBody = d.MaxAuthBody
	}
	if l.MaxHandleBytes <= 0 {
		l.MaxHandleBytes = d.MaxHandleBytes
	}
	if l.MaxCreateArgsBytes <= 0 {
		l.MaxCreateArgsBytes = d.MaxCreateArgsBytes
	}
	if l.MaxCBindingBytes <= 0 {
		l.MaxCBindingBytes = d.MaxCBindingBytes
	}
	if l.MaxLabelBytes <= 0 {
		l.MaxLabelBytes = d.MaxLabelBytes
	}
	if l.MaxListNameBytes <= 0 {
		l.MaxListNameBytes = d.MaxListNameBytes
	}
	if l.MaxPrivilegeBytes <= 0 {
		l.MaxPrivilegeBytes = d.MaxPrivilegeBytes
	}
	if l.MaxPrincipalBytes <= 0 {
		l.MaxPrincipalBytes = d.MaxPrincipalBytes
	}
	if l.MaxProofBytes <= 0 {
		l.MaxProofBytes = d.MaxProofBytes
	}
	if l.MaxAssertions <= 0 {
		l.MaxAssertions = d.MaxAssertions
	}
	return l
}

// Credential is the decoded rpc_gss_cred_t (version 3).
type Credential struct {
	Version uint32
	Proc    GSSProc
	Seq     uint32
	Service Service
	Handle  []byte
}

// Call is a decoded ONC RPC CALL message with its RPCSEC_GSS credential and
// verifier.
type Call struct {
	// Record is the complete reassembled record bytes.
	Record []byte

	// Fixed RPC Call header fields.
	XID     uint32
	MsgType uint32
	RPCVers uint32
	Prog    uint32
	Vers    uint32
	Proc    uint32

	// Credential auth wrapper.
	CredFlavor uint32
	CredBody   []byte
	CredEnd    int

	// Verifier auth wrapper.
	VerfFlavor uint32
	VerfBody   []byte
	VerfEnd    int

	// Args are the procedure-specific bytes following the verifier (the
	// sealed business payload when service=PRIVACY).
	Args []byte

	// HeaderBytes is the exact wire prefix from xid through the end of the
	// encoded credential auth parameter (flavor, body length, body and XDR
	// padding). This is the byte span the RPCSEC_GSS MIC must cover (the RPC
	// header including the credential, RFC 2203).
	HeaderBytes []byte

	// Cred is the parsed rpc_gss_cred_t.
	Cred *Credential
}

// ParseCall decodes a reassembled RPC record using default limits.
func ParseCall(record []byte) (*Call, error) {
	return ParseCallWithLimits(record, DefaultLimits())
}

// ParseCallWithLimits decodes a reassembled RPC record with explicit field
// limits. It enforces the CALL/rpcvers invariants and the RPCSEC_GSS flavor.
func ParseCallWithLimits(record []byte, limits Limits) (*Call, error) {
	lim := limits.withDefaults()
	d := NewDecoder(record)

	xid, err := d.U32()
	if err != nil {
		return nil, fmt.Errorf("%w: xid: %w", ErrBadRPCHeader, err)
	}
	msgType, err := d.U32()
	if err != nil {
		return nil, fmt.Errorf("%w: mtype: %w", ErrBadRPCHeader, err)
	}
	if msgType != RPCMsgCall {
		return nil, fmt.Errorf("%w: mtype=%d", ErrUnsupportedMsgType, msgType)
	}
	rpcVers, err := d.U32()
	if err != nil {
		return nil, fmt.Errorf("%w: rpcvers: %w", ErrBadRPCHeader, err)
	}
	if rpcVers != RPCVersion2 {
		return nil, fmt.Errorf("%w: rpcvers=%d", ErrUnsupportedRPCVersion, rpcVers)
	}
	prog, err := d.U32()
	if err != nil {
		return nil, fmt.Errorf("%w: prog: %w", ErrBadRPCHeader, err)
	}
	vers, err := d.U32()
	if err != nil {
		return nil, fmt.Errorf("%w: vers: %w", ErrBadRPCHeader, err)
	}
	proc, err := d.U32()
	if err != nil {
		return nil, fmt.Errorf("%w: proc: %w", ErrBadRPCHeader, err)
	}

	credFlavor, err := d.U32()
	if err != nil {
		return nil, fmt.Errorf("%w: credential flavor: %v", ErrBadRPCHeader, err)
	}
	if credFlavor != RPCFlavorRPCSEC_GSS {
		return nil, fmt.Errorf("%w: flavor=%d", ErrBadCredentialFlavor, credFlavor)
	}
	credBody, err := d.Opaque(lim.MaxAuthBody)
	if err != nil {
		return nil, fmt.Errorf("%w: credential body: %w", ErrBadRPCHeader, err)
	}
	credEnd := d.Pos()

	verfFlavor, err := d.U32()
	if err != nil {
		return nil, fmt.Errorf("%w: verifier flavor: %v", ErrBadRPCHeader, err)
	}
	if verfFlavor != RPCFlavorRPCSEC_GSS {
		return nil, fmt.Errorf("%w: flavor=%d", ErrBadVerifierFlavor, verfFlavor)
	}
	verfBody, err := d.Opaque(lim.MaxAuthBody)
	if err != nil {
		return nil, fmt.Errorf("%w: verifier body: %w", ErrBadRPCHeader, err)
	}
	verfEnd := d.Pos()

	args := record[d.Pos():]

	cred, err := ParseCredentialWithLimits(credBody, lim)
	if err != nil {
		return nil, err
	}

	return &Call{
		Record:      record,
		XID:         xid,
		MsgType:     msgType,
		RPCVers:     rpcVers,
		Prog:        prog,
		Vers:        vers,
		Proc:        proc,
		CredFlavor:  credFlavor,
		CredBody:    credBody,
		CredEnd:     credEnd,
		VerfFlavor:  verfFlavor,
		VerfBody:    verfBody,
		VerfEnd:     verfEnd,
		Args:        args,
		HeaderBytes: record[:credEnd],
		Cred:        cred,
	}, nil
}

// ParseCredential decodes an rpc_gss_cred_t (version 3) with default limits.
func ParseCredential(body []byte) (*Credential, error) {
	return ParseCredentialWithLimits(body, DefaultLimits())
}

// ParseCredentialWithLimits decodes rpc_gss_cred_t and rejects trailing bytes,
// wrong version, unknown proc/service and oversized handles.
func ParseCredentialWithLimits(body []byte, limits Limits) (*Credential, error) {
	lim := limits.withDefaults()
	d := NewDecoder(body)

	version, err := d.U32()
	if err != nil {
		return nil, fmt.Errorf("%w: version: %w", ErrBadCredVersion, err)
	}
	if version != GSSCredVersion3 {
		return nil, fmt.Errorf("%w: version=%d", ErrBadCredVersion, version)
	}
	procValue, err := d.U32()
	if err != nil {
		return nil, fmt.Errorf("%w: gss_proc: %w", ErrUnknownGSSProc, err)
	}
	proc := GSSProc(procValue)
	if !proc.Valid() {
		return nil, fmt.Errorf("%w: gss_proc=%d", ErrUnknownGSSProc, procValue)
	}
	seq, err := d.U32()
	if err != nil {
		return nil, fmt.Errorf("%w: seq_num: %w", ErrShortMessage, err)
	}
	serviceValue, err := d.U32()
	if err != nil {
		return nil, fmt.Errorf("%w: service: %w", ErrUnknownService, err)
	}
	service := Service(serviceValue)
	if !service.Valid() {
		return nil, fmt.Errorf("%w: service=%d", ErrUnknownService, serviceValue)
	}
	handle, err := d.Opaque(lim.MaxHandleBytes)
	if err != nil {
		return nil, fmt.Errorf("handle: %w", err)
	}
	if d.Remaining() != 0 {
		return nil, fmt.Errorf("%w: %d trailing bytes in rpc_gss_cred_t", ErrBadRPCHeader, d.Remaining())
	}
	return &Credential{
		Version: version,
		Proc:    proc,
		Seq:     seq,
		Service: service,
		Handle:  handle,
	}, nil
}

// ValidateSequence enforces the RFC 2203 MAXSEQ rule: seq_num > 0x80000000 is
// illegal.
func ValidateSequence(seq uint32) error {
	if seq > MaxSeq {
		return fmt.Errorf("%w: seq_num=%d", ErrSeqTooLarge, seq)
	}
	return nil
}
