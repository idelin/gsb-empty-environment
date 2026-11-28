// Package rpki implements an offline RPKI Relying Party validator with zero
// external dependencies (Go standard library only).
//
// It validates the CMS SignedData shell of RFC 6488 signed objects, the
// Manifest (RFC 9286) integrity and anti-rollback policy, and Route Origin
// Authorizations (RFC 9582, formerly RFC 6482) against the RFC 3779 IP
// address inheritance chain.
//
// The entry points are:
//
//   - NewValidator / Validator.VerifySignedObject for generic signed-object
//     shell validation,
//   - Validator.VerifyManifest for Manifest validation and repository
//     directory Fail-Closed checking,
//   - Validator.VerifyROA for ROA validation and prefix authorization,
//   - ParseIPAddrBlocks / IPSet for RFC 3779 extension handling.
package rpki
