// Package rpcgssv3 is a dependency-free verification core for a storage
// front-end RPC authentication gateway. It implements:
//
//   - ONC RPC Record Marking reassembly (RFC 5531): 32-bit big-endian
//     fragment headers (high bit = last fragment, low 31 bits = length),
//     zero-length non-last fragment rejection, total/fragment length policy
//     caps and strict XDR 4-byte zero-padding validation.
//   - XDR decoding of the RFC 5531 RPC CALL header (xid, mtype=0,
//     rpcvers=2, prog/vers/proc), the RPCSEC_GSS credential/verifier auth
//     wrappers (flavor 6) and rpc_gss_cred_t (version=3; gss_proc
//     DATA/INIT/CONTINUE_INIT/DESTROY/CREATE/LIST; seq_num; service
//     NONE/INTEGRITY/PRIVACY; handle).
//   - RFC 2203 / RFC 7861 sequence enforcement: MAXSEQ (0x80000000) rejection
//     and a configurable-width per-handle sliding bitmap replay window that
//     blocks duplicates and behind-window sequences before business payload
//     unpack.
//   - Service-level downgrade enforcement against context/policy minima and
//     injection of caller-supplied MIC/Wrap verification callbacks. The MIC is
//     checked over the exact XDR-encoded RPC Call header prefix including the
//     credential (Call.HeaderBytes).
//   - RFC 7861 RPCSEC_GSS3_CREATE verification: parent handle binding,
//     transport channel-binding digest comparison, and Label / Privilege /
//     Multi-Principal assertion authorization as a strict subset of the
//     parent principal's closure, including internal-principal proof
//     validation.
//   - DESTROY verification (sequence, handle, MIC) before revoking a
//     registry context, defeating forged teardown.
//
// The package imports only the Go standard library. Typical use:
//
//	reg := rpcgssv3.NewRegistry(rpcgssv3.WithRegistryWindowWidth(64),
//	    rpcgssv3.WithHandleAllocator(myAllocator))
//	reg.Register(rpcgssv3.NewContext(rpcgssv3.ContextSpec{
//	    Handle: parentHandle, Principal: "tenant-root",
//	    MinService: rpcgssv3.ServicePrivacy, Closure: closure,
//	}))
//	v := rpcgssv3.NewVerifier(reg, rpcgssv3.StrictStoragePolicy(), myMICFunc)
//	v.Unwrap = myWrapFunc
//	v.VerifyPrincipalProof = myProofFunc
//	dec, err := v.VerifyStream(conn, rpcgssv3.FramePolicy{MaxMessageBytes: 1 << 20},
//	    rpcgssv3.WithChannelBindings(tlsChannelDigest))
//	if err != nil { /* reject and close */ }
//	switch dec.Action {
//	case rpcgssv3.ActionCreate:
//	    // dec.Child is the registered composite context.
//	case rpcgssv3.ActionData:
//	    // dec.Payload is the unpacked business request.
//	case rpcgssv3.ActionDestroy:
//	    // dec.Destroyed is revoked.
//	}
package rpcgssv3
