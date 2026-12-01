// Package certverify parses and verifies OpenSSH v01 user and host
// certificates directly from their SSH wire format using only the Go
// standard library.
//
// Parsing is strict about field lengths, trailing data, the reserved field,
// and lexicographically ordered option tables. Verification establishes CA
// trust, checks the CA signature, and applies zero-trust authorization policy
// for certificate purpose, validity, principals, and critical options.
package certverify
