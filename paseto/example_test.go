package paseto_test

import (
	"fmt"
	"time"

	"formal.local/w29-6080add11f/paseto"
)

func ExampleSign_verify() {
	pub, priv, err := paseto.GenerateEd25519Key()
	if err != nil {
		panic(err)
	}
	implicit := []byte("tenant-42|tls-channel-binding")
	token, err := paseto.Sign(priv, []byte(`{"ok":true}`), &paseto.Options{
		ImplicitAssertion: implicit,
	})
	if err != nil {
		panic(err)
	}
	message, err := paseto.Verify(pub, token, &paseto.Options{
		ImplicitAssertion: implicit,
	})
	if err != nil {
		panic(err)
	}
	fmt.Println(string(message))
	// Output: {"ok":true}
}

func ExampleEncrypt_decrypt() {
	key, err := paseto.GenerateLocalKey()
	if err != nil {
		panic(err)
	}
	token, err := paseto.Encrypt(key, []byte("secret"), nil)
	if err != nil {
		panic(err)
	}
	plaintext, err := paseto.Decrypt(key, []byte(token), nil)
	if err != nil {
		panic(err)
	}
	fmt.Println(string(plaintext))
	// Output: secret
}

func ExampleClaims() {
	pub, priv, err := paseto.GenerateEd25519Key()
	if err != nil {
		panic(err)
	}
	now := time.Now().UTC()
	claims := &paseto.Claims{
		RegisteredClaims: paseto.RegisteredClaims{
			Issuer:     "auth.platform",
			Audience:   &paseto.Audience{},
			Expiration: &paseto.NumericDate{Time: now.Add(time.Hour)},
		},
	}
	_ = claims.Audience.UnmarshalJSON([]byte(`"billing-api"`))
	token, err := paseto.SignClaims(priv, claims, nil)
	if err != nil {
		panic(err)
	}
	parsed, err := paseto.VerifyClaims(pub, token, paseto.ExpectedClaims{
		Issuer:   "auth.platform",
		Audience: "billing-api",
		Now:      now,
	}, nil)
	if err != nil {
		panic(err)
	}
	fmt.Println(parsed.Issuer)
	// Output: auth.platform
}
