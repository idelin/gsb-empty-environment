// Package stepup implements RFC 9470 (OAuth 2.0 Step-Up Authentication
// Challenge Protocol) enforcement for high-sensitivity payment and funds
// transfer resource servers.
//
// The package depends only on the Go standard library. It consumes identity
// claims that have already been signature-verified by an upstream token
// validator (a JWT verifier or an OAuth introspection client) and evaluates
// them against a per-interface Policy: an ordered ladder of acceptable ACR
// values and a maximum authentication age (max_age).
//
// When the presented authentication context is insufficient the middleware
// blocks the business request with HTTP 401 and a canonical, RFC 9110
// quoted-string-escaped WWW-Authenticate: Bearer challenge carrying
// error="insufficient_user_authentication", acr_values and max_age.
//
// After the client completes step-up re-authentication, VerifyStepUp checks
// the fresh credential against the issued challenge: the ACR must meet the
// policy floor, auth_time must be strictly newer than the challenge issuance
// baseline, and sub must match the original session. Old-credential replay,
// ACR downgrade, cross-account session switching and negative or overflowing
// auth_time values are all rejected.
//
// Typical wiring, with an upstream authentication middleware that has
// already verified the bearer token and placed its claims in the context:
//
//	policy, err := stepup.NewPolicy(
//	    []string{"urn:example:acr:loa2", "urn:example:acr:loa3"},
//	    "urn:example:acr:loa2",
//	    300*time.Second,
//	)
//	if err != nil { log.Fatal(err) }
//	stepUp := stepup.NewMiddleware(policy, stepup.ContextClaimsExtractor)
//	transferHandler := stepUp.Wrap(paymentTransferHandler)
//
// The upstream verifier attaches claims with stepup.WithClaims. For the
// post-re-authentication check, retain the Challenge returned (or store it
// in a ChallengeStore) and call stepup.VerifyStepUp with the new claims.
package stepup
