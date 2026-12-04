// Package prins implements the receiving-SEPP security checks for 5G N32-f
// PRINS messages relayed through IPX intermediaries.
//
// The verifier is deliberately strict and standard-library only. It:
//   - parses the N32-f envelope and validates the reformatted JWE;
//   - authenticates dataToIntegrityProtectBlock as JWE AAD;
//   - decrypts dataToIntegrityProtectAndCipherBlock with AES-GCM;
//   - verifies every modification-block JWS with HS256 or ES256;
//   - enforces the negotiated exact-pointer modification allow-list, with
//     hard deny rules for SUPI, authentication and context identity fields;
//   - binds every JWS to securityContextId and rejects replay with a
//     per-context, per-IPX sliding sequence window.
//
// The wire profile is illustrated in README.md.
package prins
