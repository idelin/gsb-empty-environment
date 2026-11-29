// Package rpki provides strict, dependency-free verification primitives
// for RPKI repository synchronization services.
//
// # Capabilities
//
//   - Strict X.690 DER decoding (der.go): indefinite lengths, non-canonical
//     length octets, non-minimal INTEGERs, mis-ordered SET OF members and
//     trailing bytes after the outer encoding are all rejected.
//   - RFC 5652 / RFC 6488 CMS SignedData verification (cms.go, cert.go):
//     RPKI profile enforcement, embedded EE certificate validity checks,
//     RSASSA-PKCS1-v1_5 SHA-256 signature verification and validation of
//     the signedAttributes messageDigest against the real eContent hash.
//   - RFC 9286 RPKI Manifest parsing (manifest.go): version, non-negative
//     manifestNumber, thisUpdate/nextUpdate window, SHA-256 file hashes and
//     unsafe/duplicate file name rejection, plus hosted-file verification.
//   - Per-AKI anti-rollback and anti-freeze state machine (store.go):
//     manifestNumber must strictly increase, thisUpdate must not regress,
//     and expired manifests (now after nextUpdate) are refused. Both an
//     in-memory and an atomic JSON file state store are provided.
//
// # Typical use
//
//	validator := rpki.NewValidator(rpki.NewMemoryStore())
//	obj, manifest, err := validator.ValidateAndAccept(cmsBytes, rpki.VerifyOptions{
//	    Parent: caCertificate,
//	})
//	if err != nil {
//	    return err // signature failure, rollback attempt, expiry, ...
//	}
//	if err := manifest.VerifyFiles(repositoryFS, rpki.FileVerifyOptions{
//	    RejectExtras: true,
//	}); err != nil {
//	    return err // missing, tampered or unexpected files
//	}
//
// Only the Go standard library is used.
package rpki
