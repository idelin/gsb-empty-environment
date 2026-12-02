package rpcgssv3

import "errors"

// Sentinel errors returned by the package. Callers should use errors.Is to
// classify failures. All wire/ policy violations fail closed.
var (
	// ErrShortMessage indicates that the record or XDR buffer ended before a
	// required field could be read.
	ErrShortMessage = errors.New("rpcgssv3: truncated RPC/XDR message")

	// ErrNonZeroPadding indicates that XDR 4-byte alignment padding bytes
	// following a variable-length opaque/string were not zero.
	ErrNonZeroPadding = errors.New("rpcgssv3: non-zero XDR alignment padding")

	// ErrInvalidUTF8 indicates that an XDR string was not valid UTF-8.
	ErrInvalidUTF8 = errors.New("rpcgssv3: XDR string is not valid UTF-8")

	// ErrFieldTooLong indicates that an XDR field exceeded its configured max.
	ErrFieldTooLong = errors.New("rpcgssv3: XDR field exceeds configured maximum length")

	// ErrZeroLengthFragment rejects a non-last Record Marking fragment whose
	// declared length is zero (the slow zero-length fragment exhaustion vector).
	ErrZeroLengthFragment = errors.New("rpcgssv3: non-last Record Marking fragment has zero length")

	// ErrFragmentTooLarge indicates that a single fragment exceeds the policy.
	ErrFragmentTooLarge = errors.New("rpcgssv3: Record Marking fragment exceeds policy limit")

	// ErrMessageTooLarge indicates that the reassembled record exceeds the
	// policy maximum total length.
	ErrMessageTooLarge = errors.New("rpcgssv3: reassembled RPC record exceeds policy limit")

	// ErrFragmentLengthMismatch indicates that the supplied fragment payload
	// length does not match the length declared in its header.
	ErrFragmentLengthMismatch = errors.New("rpcgssv3: fragment payload length mismatch")

	// ErrBadRPCHeader indicates a structurally invalid RPC Call header.
	ErrBadRPCHeader = errors.New("rpcgssv3: malformed RPC Call header")

	// ErrUnsupportedMsgType is returned when mtype is not CALL (0).
	ErrUnsupportedMsgType = errors.New("rpcgssv3: RPC mtype is not CALL(0)")

	// ErrUnsupportedRPCVersion is returned when rpcvers is not 2.
	ErrUnsupportedRPCVersion = errors.New("rpcgssv3: RPC version is not 2")

	// ErrBadCredentialFlavor is returned when the credential flavor is not
	// RPCSEC_GSS (6).
	ErrBadCredentialFlavor = errors.New("rpcgssv3: credential flavor is not RPCSEC_GSS(6)")

	// ErrBadVerifierFlavor is returned when the verifier flavor is not
	// RPCSEC_GSS (6).
	ErrBadVerifierFlavor = errors.New("rpcgssv3: verifier flavor is not RPCSEC_GSS(6)")

	// ErrBadCredVersion is returned when rpc_gss_cred_t.version is not 3
	// (RPCSEC_GSSv3).
	ErrBadCredVersion = errors.New("rpcgssv3: rpc_gss_cred_t version is not 3")

	// ErrUnknownGSSProc is returned for an unsupported rpc_gss_proc value.
	ErrUnknownGSSProc = errors.New("rpcgssv3: unknown rpc_gss_proc")

	// ErrUnknownService is returned for an unsupported rpc_gss_svc value.
	ErrUnknownService = errors.New("rpcgssv3: unknown rpc_gss_svc service")

	// ErrSeqTooLarge rejects seq_num greater than MAXSEQ (0x80000000).
	ErrSeqTooLarge = errors.New("rpcgssv3: sequence number exceeds MAXSEQ 0x80000000")

	// ErrSeqReplayed rejects a sequence number already seen inside the
	// per-handle sliding replay window.
	ErrSeqReplayed = errors.New("rpcgssv3: duplicate sequence number inside replay window")

	// ErrSeqTooOld rejects a sequence number that fell behind the window
	// lower bound.
	ErrSeqTooOld = errors.New("rpcgssv3: sequence number behind replay window lower bound")

	// ErrContextNotFound is returned when no registry context matches a handle.
	ErrContextNotFound = errors.New("rpcgssv3: no active context for handle")

	// ErrContextExists is returned when registering a handle already present.
	ErrContextExists = errors.New("rpcgssv3: context handle already registered")

	// ErrContextRevoked is returned when a handle belongs to a revoked/destroyed
	// context.
	ErrContextRevoked = errors.New("rpcgssv3: context is revoked or destroyed")

	// ErrServiceDowngrade rejects a service level below the context/policy
	// minimum (e.g. INTEGRITY/NONE when PRIVACY is required).
	ErrServiceDowngrade = errors.New("rpcgssv3: security service downgrade below required minimum")

	// ErrMICVerification wraps a rejection from the injected MIC callback.
	ErrMICVerification = errors.New("rpcgssv3: MIC verification failed")

	// ErrMICVerifierMissing is returned when no MIC callback was injected for a
	// message that requires a verifier.
	ErrMICVerifierMissing = errors.New("rpcgssv3: MIC verification callback not configured")

	// ErrUnwrapMissing is returned for a PRIVACY payload when no Wrap callback
	// was injected.
	ErrUnwrapMissing = errors.New("rpcgssv3: Wrap/unwrap callback not configured for PRIVACY payload")

	// ErrUnwrapFailed wraps a failure from the injected Wrap callback.
	ErrUnwrapFailed = errors.New("rpcgssv3: payload unwrap failed")

	// ErrChannelBindingMissing is returned when the caller did not supply the
	// current transport channel binding digest.
	ErrChannelBindingMissing = errors.New("rpcgssv3: transport channel bindings not supplied")

	// ErrChannelBindingMismatch rejects CREATE channel bindings that do not
	// match the current transport channel.
	ErrChannelBindingMismatch = errors.New("rpcgssv3: channel bindings do not match transport channel")

	// ErrParentHandleMismatch rejects a CREATE request whose embedded parent
	// handle differs from the credential handle.
	ErrParentHandleMismatch = errors.New("rpcgssv3: CREATE parent handle does not bind to credential handle")

	// ErrUnknownAssertion rejects an unknown RPCSEC_GSSv3 assertion union tag.
	ErrUnknownAssertion = errors.New("rpcgssv3: unknown RPCSEC_GSSv3 assertion type")

	// ErrTooManyAssertions rejects an assertion list above the policy limit.
	ErrTooManyAssertions = errors.New("rpcgssv3: assertion list exceeds policy limit")

	// ErrLabelNotAuthorized rejects a Label Assertion outside the parent
	// principal's authorized label closure.
	ErrLabelNotAuthorized = errors.New("rpcgssv3: label outside parent authorization closure")

	// ErrPrivilegeNotAuthorized rejects a Privilege Assertion containing
	// privileges outside the parent principal's grant set.
	ErrPrivilegeNotAuthorized = errors.New("rpcgssv3: privilege outside parent authorization closure")

	// ErrInvalidPrivilegeSet indicates a malformed canonical privilege ID set.
	ErrInvalidPrivilegeSet = errors.New("rpcgssv3: malformed privilege ID set encoding")

	// ErrMultiPrincipalDenied rejects a Multi-Principal assertion whose
	// internal principal is outside the parent delegation closure.
	ErrMultiPrincipalDenied = errors.New("rpcgssv3: multi-principal outside parent delegation closure")

	// ErrPrincipalProofMissing is returned when a Multi-Principal assertion is
	// present but no proof verifier callback was injected.
	ErrPrincipalProofMissing = errors.New("rpcgssv3: multi-principal proof verifier not configured")

	// ErrPrincipalProofInvalid wraps a failed internal-principal proof check.
	ErrPrincipalProofInvalid = errors.New("rpcgssv3: multi-principal proof invalid")
)
