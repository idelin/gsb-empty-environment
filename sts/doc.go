// Package sts implements an importable RFC 8693 token exchange core using
// only the Go standard library.
//
// The package validates grant_type=urn:ietf:params:oauth:grant-type:
// token-exchange requests, verifies self-contained JWT subject and actor
// tokens with RS/PS, ES and HS algorithms, and validates the iss, exp, nbf
// and aud registered claims.
//
// Delegation mode (actor_token present) nests a new act entry in front of
// the subject token's existing actor chain while retaining the outer caller
// subject. The chain is bounded by MaxDelegationDepth and every exchange
// rejects circular delegation. Impersonation mode (authenticated caller
// whose subject differs from the token subject) requires an explicit,
// tenant-scoped policy grant naming the target subject and permitted scopes.
//
// Every issued token is strictly attenuated relative to its inputs:
//   - scope is an intersection with the subject token's scopes;
//   - aud/resource values must already appear in the subject token aud claim;
//   - exp can only be shortened, never extended;
//   - requested_token_type must match the subject token type;
//   - actor, caller and subject token tenants must agree, preventing
//     cross-tenant subject confusion.
package sts
