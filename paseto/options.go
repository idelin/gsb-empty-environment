package paseto

// Options carries the authenticated, non-payload inputs of a v4 operation.
// Footer and ImplicitAssertion are both bound cryptographically through PAE:
// changing either one after issuance makes verification fail.
type Options struct {
	// Footer is the raw, publicly visible footer. When KeyID is set it must be
	// either empty or a JSON object, and the PASERK "kid" is embedded into it.
	Footer []byte

	// ImplicitAssertion is never serialized into the token but is bound into
	// the signature/tag via PAE. Typical values are tenant ids or TLS channel
	// binding material; reusing a token in another context fails verification.
	ImplicitAssertion []byte

	// KeyID, when non-empty, is embedded in / required from the JSON footer.
	KeyID string

	// nonce is package-private and exists solely for deterministic tests.
	nonce []byte
}

// WithNonce returns a copy of opts with a fixed nonce. Production callers
// must never set this; v4.local encryption draws a random 32-byte nonce.
func (o Options) WithNonce(nonce []byte) Options {
	cp := o
	cp.nonce = append([]byte(nil), nonce...)
	return cp
}

func (o *Options) implicit() []byte {
	if o == nil || o.ImplicitAssertion == nil {
		return []byte{}
	}
	return o.ImplicitAssertion
}

func (o *Options) footer() []byte {
	if o == nil || o.Footer == nil {
		return []byte{}
	}
	return o.Footer
}
