package openpgp

import (
	"bytes"
	"errors"
	"testing"
	"time"
)

func TestValidSigningSubkeyDetachedAndInline(t *testing.T) {
	primary := makeTestKey(t, 1, testKeyTime, PubKeyAlgoEd25519)
	subkey := makeTestKey(t, 2, testKeyTime, PubKeyAlgoEd25519)
	certData := makeTestCertificate(t, primary, subkey, defaultCertificateOptions())
	cert, err := ParseCertificate(certData)
	if err != nil {
		t.Fatalf("ParseCertificate: %v", err)
	}
	if err := cert.Validate(testNow); err != nil {
		t.Fatalf("Validate: %v", err)
	}

	artifact := []byte("Go module archive\n")
	signatureBody := makeDataSignature(t, subkey, artifact, testSigTime, signatureOptions{})
	signaturePacket := newPacket(TagSignature, signatureBody)
	if err := cert.VerifyDetached(artifact, signaturePacket, testNow); err != nil {
		t.Fatalf("VerifyDetached: %v", err)
	}

	if err := cert.VerifyDetached(append(artifact, '!'), signaturePacket, testNow); !errors.Is(err, ErrInvalidSignature) {
		t.Fatalf("tampered artifact error = %v", err)
	}

	message := append(makeLiteralPacket(artifact), signaturePacket...)
	literal, err := cert.VerifyMessage(message, testNow)
	if err != nil {
		t.Fatalf("VerifyMessage: %v", err)
	}
	if !bytes.Equal(literal.Data, artifact) || literal.Format != 'b' {
		t.Fatalf("unexpected literal data: %+v", literal)
	}
}

func TestRFC9580Ed25519AndLegacyEdDSASignatures(t *testing.T) {
	primary := makeTestKey(t, 3, testKeyTime, PubKeyAlgoEd25519)
	subkey := makeTestKey(t, 4, testKeyTime, PubKeyAlgoEd25519)
	certData := makeTestCertificate(t, primary, subkey, defaultCertificateOptions())
	cert, err := ParseCertificate(certData)
	if err != nil {
		t.Fatalf("ParseCertificate: %v", err)
	}

	artifact := []byte("native Ed25519 artifact")
	signatureBody := makeDataSignature(t, subkey, artifact, testSigTime, signatureOptions{})
	if err := cert.VerifyDetached(artifact, newPacket(TagSignature, signatureBody), testNow); err != nil {
		t.Fatalf("RFC 9580 Ed25519 VerifyDetached: %v", err)
	}
	sha512Signature := makeDataSignature(t, subkey, artifact, testSigTime, signatureOptions{hashAlg: HashAlgoSHA512})
	if err := cert.VerifyDetached(artifact, newPacket(TagSignature, sha512Signature), testNow); err != nil {
		t.Fatalf("SHA-512 Ed25519 VerifyDetached: %v", err)
	}

	legacyPrimary := makeTestKey(t, 5, testKeyTime, PubKeyAlgoEdDSA)
	legacySubkey := makeTestKey(t, 6, testKeyTime, PubKeyAlgoEdDSA)
	legacyCertData := makeTestCertificate(t, legacyPrimary, legacySubkey, defaultCertificateOptions())
	legacyCert, err := ParseCertificate(legacyCertData)
	if err != nil {
		t.Fatalf("legacy ParseCertificate: %v", err)
	}
	legacySig := makeDataSignature(t, legacySubkey, artifact, testSigTime, signatureOptions{})
	if err := legacyCert.VerifyDetached(artifact, newPacket(TagSignature, legacySig), testNow); err != nil {
		t.Fatalf("legacy VerifyDetached: %v", err)
	}
}

func TestAllSecuritySubpacketsRequireHashedArea(t *testing.T) {
	key := makeTestKey(t, 28, testKeyTime, PubKeyAlgoEd25519)
	artifact := []byte("hashed-only security metadata")

	tests := []struct {
		name string
		opts signatureOptions
	}{
		{
			name: "signature creation time",
			opts: signatureOptions{
				omitCreation: true,
				unhashed:     makeSubpacket(SubpacketSigCreationTime, false, uint32ToBytes(uint32(testSigTime.Unix()))),
			},
		},
		{
			name: "signature expiration time",
			opts: signatureOptions{
				unhashed: makeSubpacket(SubpacketSigExpirationTime, false, uint32ToBytes(3600)),
			},
		},
		{
			name: "key expiration time",
			opts: signatureOptions{
				unhashed: makeSubpacket(SubpacketKeyExpirationTime, false, uint32ToBytes(3600)),
			},
		},
		{
			name: "key flags",
			opts: signatureOptions{
				unhashed: makeSubpacket(SubpacketKeyFlags, false, []byte{KeyFlagSign}),
			},
		},
		{
			name: "revocation reason",
			opts: signatureOptions{
				unhashed: makeSubpacket(SubpacketRevocationReason, false, []byte{1}),
			},
		},
		{
			name: "issuer fingerprint",
			opts: signatureOptions{
				omitIssuer: true,
				unhashed:   makeSubpacket(SubpacketIssuerFingerprint, false, append([]byte{4}, key.fingerprint()...)),
			},
		},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			body := makeDataSignature(t, key, artifact, testSigTime, test.opts)
			if _, err := ParseSignature(newPacket(TagSignature, body)); !errors.Is(err, ErrUnauthenticatedSubpacket) {
				t.Fatalf("error = %v, want unauthenticated subpacket", err)
			}
		})
	}
}

func TestHashedCreationTimeTamperAndFutureSignatureRejected(t *testing.T) {
	primary := makeTestKey(t, 29, testKeyTime, PubKeyAlgoEd25519)
	subkey := makeTestKey(t, 30, testKeyTime, PubKeyAlgoEd25519)
	certData := makeTestCertificate(t, primary, subkey, defaultCertificateOptions())
	cert, err := ParseCertificate(certData)
	if err != nil {
		t.Fatalf("ParseCertificate: %v", err)
	}
	artifact := []byte("creation-time target")
	body := makeDataSignature(t, subkey, artifact, testSigTime, signatureOptions{})

	// The first hashed subpacket is signature creation time. Flipping a bit
	// there changes authenticated metadata and invalidates the signature.
	tampered := cloneBytes(body)
	tampered[8] ^= 0x01
	if err := cert.VerifyDetached(artifact, newPacket(TagSignature, tampered), testNow); !errors.Is(err, ErrInvalidSignature) {
		t.Fatalf("tampered hashed creation time error = %v", err)
	}

	future := makeDataSignature(t, subkey, artifact, testNow.Add(time.Hour), signatureOptions{})
	if err := cert.VerifyDetached(artifact, newPacket(TagSignature, future), testNow); !errors.Is(err, ErrInvalidSignature) {
		t.Fatalf("future signature error = %v", err)
	}
}

func TestPrimaryKeyCanSignWithoutSubkeyBinding(t *testing.T) {
	primary := makeTestKey(t, 7, testKeyTime, PubKeyAlgoEd25519)
	subkey := makeTestKey(t, 8, testKeyTime, PubKeyAlgoEd25519)
	certData := makeTestCertificate(t, primary, subkey, defaultCertificateOptions())
	cert, err := ParseCertificate(certData)
	if err != nil {
		t.Fatalf("ParseCertificate: %v", err)
	}
	artifact := []byte("primary artifact")
	sig := makeDataSignature(t, primary, artifact, testSigTime, signatureOptions{})
	if err := cert.VerifyDetached(artifact, newPacket(TagSignature, sig), testNow); err != nil {
		t.Fatalf("primary VerifyDetached: %v", err)
	}
}

func TestPrimaryKeyWithoutSignFlagCannotSign(t *testing.T) {
	primary := makeTestKey(t, 33, testKeyTime, PubKeyAlgoEd25519)
	subkey := makeTestKey(t, 34, testKeyTime, PubKeyAlgoEd25519)
	opts := defaultCertificateOptions()
	flags := uint8(KeyFlagCertify)
	opts.primaryFlags = &flags
	certData := makeTestCertificate(t, primary, subkey, opts)
	cert, err := ParseCertificate(certData)
	if err != nil {
		t.Fatalf("ParseCertificate: %v", err)
	}
	artifact := []byte("primary no-sign flag target")
	sig := makeDataSignature(t, primary, artifact, testSigTime, signatureOptions{})
	if err := cert.VerifyDetached(artifact, newPacket(TagSignature, sig), testNow); !errors.Is(err, ErrInvalidBinding) {
		t.Fatalf("primary no-sign error = %v", err)
	}
}

func TestUnhashedSecurityClaimsAreIgnored(t *testing.T) {
	primary := makeTestKey(t, 9, testKeyTime, PubKeyAlgoEd25519)
	subkey := makeTestKey(t, 10, testKeyTime, PubKeyAlgoEd25519)
	certData := makeTestCertificate(t, primary, subkey, defaultCertificateOptions())
	cert, err := ParseCertificate(certData)
	if err != nil {
		t.Fatalf("ParseCertificate: %v", err)
	}

	fakeTime := testSigTime.Add(48 * time.Hour)
	attacker := makeTestKey(t, 11, testKeyTime, PubKeyAlgoEd25519)
	unhashed := append(
		makeSubpacket(SubpacketSigCreationTime, false, uint32ToBytes(uint32(fakeTime.Unix()))),
		makeSubpacket(SubpacketIssuerFingerprint, false, append([]byte{4}, attacker.fingerprint()...))...,
	)
	artifact := []byte("unhashed injection target")
	signaturePacket := newPacket(TagSignature, makeDataSignature(t, subkey, artifact, testSigTime, signatureOptions{
		unhashed: unhashed,
	}))

	if err := cert.VerifyDetached(artifact, signaturePacket, testNow); err != nil {
		t.Fatalf("VerifyDetached must ignore unhashed claims: %v", err)
	}
	parsed, err := ParseSignature(signaturePacket)
	if err != nil {
		t.Fatalf("ParseSignature: %v", err)
	}
	if !parsed.CreationTime.Equal(testSigTime) {
		t.Fatalf("creation time came from unhashed area: %v", parsed.CreationTime)
	}
	if !bytes.Equal(parsed.IssuerFingerprint, subkey.fingerprint()) {
		t.Fatal("issuer fingerprint came from unhashed area")
	}

	onlyUnhashed := makeDataSignature(t, subkey, artifact, testSigTime, signatureOptions{
		omitCreation: true,
		unhashed:     makeSubpacket(SubpacketSigCreationTime, false, uint32ToBytes(uint32(testSigTime.Unix()))),
	})
	if _, err := ParseSignature(newPacket(TagSignature, onlyUnhashed)); !errors.Is(err, ErrUnauthenticatedSubpacket) {
		t.Fatalf("unhashed-only creation time error = %v", err)
	}
}

func TestUnknownCriticalSubpacketRejected(t *testing.T) {
	key := makeTestKey(t, 12, testKeyTime, PubKeyAlgoEd25519)
	artifact := []byte("critical subpacket target")
	unknownCritical := makeSubpacket(100, true, []byte{1, 2, 3})

	for _, test := range []struct {
		name string
		opts signatureOptions
	}{
		{
			name: "hashed area",
			opts: signatureOptions{hashedExtra: unknownCritical},
		},
		{
			name: "unhashed area",
			opts: signatureOptions{unhashed: unknownCritical},
		},
	} {
		t.Run(test.name, func(t *testing.T) {
			signatureBody := makeDataSignature(t, key, artifact, testSigTime, test.opts)
			_, err := ParseSignature(newPacket(TagSignature, signatureBody))
			if !errors.Is(err, ErrUnknownCriticalSubpacket) {
				t.Fatalf("error = %v, want unknown critical subpacket", err)
			}
		})
	}

	nonCritical := makeDataSignature(t, key, artifact, testSigTime, signatureOptions{
		hashedExtra: makeSubpacket(100, false, []byte{1, 2, 3}),
	})
	if _, err := ParseSignature(newPacket(TagSignature, nonCritical)); err != nil {
		t.Fatalf("unknown non-critical subpacket rejected: %v", err)
	}
}

func TestDuplicateHashedSecuritySubpacketsRejected(t *testing.T) {
	key := makeTestKey(t, 32, testKeyTime, PubKeyAlgoEd25519)
	artifact := []byte("duplicate security metadata")
	fakeTime := testSigTime.Add(time.Hour)
	body := makeDataSignature(t, key, artifact, testSigTime, signatureOptions{
		hashedExtra: makeSubpacket(SubpacketSigCreationTime, false, uint32ToBytes(uint32(fakeTime.Unix()))),
	})
	if _, err := ParseSignature(newPacket(TagSignature, body)); !errors.Is(err, ErrMalformedPacket) {
		t.Fatalf("duplicate hashed creation time error = %v", err)
	}
}

func TestRevokedKeysRejected(t *testing.T) {
	primary := makeTestKey(t, 13, testKeyTime, PubKeyAlgoEd25519)
	subkey := makeTestKey(t, 14, testKeyTime, PubKeyAlgoEd25519)
	artifact := []byte("revocation target")
	dataSig := makeDataSignature(t, subkey, artifact, testSigTime, signatureOptions{})

	t.Run("subkey", func(t *testing.T) {
		opts := defaultCertificateOptions()
		opts.subkeyRevoked = true
		certData := makeTestCertificate(t, primary, subkey, opts)
		cert, err := ParseCertificate(certData)
		if err != nil {
			t.Fatalf("ParseCertificate: %v", err)
		}
		if err := cert.VerifyDetached(artifact, newPacket(TagSignature, dataSig), testNow); !errors.Is(err, ErrRevokedKey) {
			t.Fatalf("subkey revocation error = %v", err)
		}
	})

	t.Run("primary", func(t *testing.T) {
		opts := defaultCertificateOptions()
		opts.primaryRevoked = true
		certData := makeTestCertificate(t, primary, subkey, opts)
		cert, err := ParseCertificate(certData)
		if err != nil {
			t.Fatalf("ParseCertificate: %v", err)
		}
		if err := cert.Validate(testNow); !errors.Is(err, ErrRevokedKey) {
			t.Fatalf("Validate revocation error = %v", err)
		}
		if err := cert.VerifyDetached(artifact, newPacket(TagSignature, dataSig), testNow); !errors.Is(err, ErrRevokedKey) {
			t.Fatalf("primary revocation error = %v", err)
		}
	})
}

func TestFutureRevocationIsNotYetEffective(t *testing.T) {
	primary := makeTestKey(t, 15, testKeyTime, PubKeyAlgoEd25519)
	subkey := makeTestKey(t, 16, testKeyTime, PubKeyAlgoEd25519)
	opts := defaultCertificateOptions()
	opts.subkeyRevoked = true
	opts.revocationTime = testNow.Add(time.Hour)
	certData := makeTestCertificate(t, primary, subkey, opts)
	cert, err := ParseCertificate(certData)
	if err != nil {
		t.Fatalf("ParseCertificate: %v", err)
	}
	artifact := []byte("not yet revoked")
	sig := makeDataSignature(t, subkey, artifact, testSigTime, signatureOptions{})
	if err := cert.VerifyDetached(artifact, newPacket(TagSignature, sig), testNow); err != nil {
		t.Fatalf("future revocation should not apply: %v", err)
	}
}

func TestExpiredKeysRejected(t *testing.T) {
	primary := makeTestKey(t, 17, testKeyTime, PubKeyAlgoEd25519)
	subkey := makeTestKey(t, 18, testKeyTime, PubKeyAlgoEd25519)
	artifact := []byte("expiry target")

	t.Run("subkey", func(t *testing.T) {
		opts := defaultCertificateOptions()
		expiration := uint32(48 * 60 * 60)
		opts.bindingExpiration = &expiration
		certData := makeTestCertificate(t, primary, subkey, opts)
		cert, err := ParseCertificate(certData)
		if err != nil {
			t.Fatalf("ParseCertificate: %v", err)
		}
		sig := makeDataSignature(t, subkey, artifact, testSigTime, signatureOptions{})
		if err := cert.VerifyDetached(artifact, newPacket(TagSignature, sig), testNow); !errors.Is(err, ErrExpiredKey) {
			t.Fatalf("subkey expiry error = %v", err)
		}
	})

	t.Run("primary", func(t *testing.T) {
		opts := defaultCertificateOptions()
		expiration := uint32(48 * 60 * 60)
		opts.primaryExpiration = &expiration
		certData := makeTestCertificate(t, primary, subkey, opts)
		cert, err := ParseCertificate(certData)
		if err != nil {
			t.Fatalf("ParseCertificate: %v", err)
		}
		if err := cert.Validate(testNow); !errors.Is(err, ErrExpiredKey) {
			t.Fatalf("primary expiry error = %v", err)
		}
	})

	t.Run("signature", func(t *testing.T) {
		certData := makeTestCertificate(t, primary, subkey, defaultCertificateOptions())
		cert, err := ParseCertificate(certData)
		if err != nil {
			t.Fatalf("ParseCertificate: %v", err)
		}
		sig := makeDataSignature(t, subkey, artifact, testSigTime, signatureOptions{
			hashedExtra: makeSubpacket(SubpacketSigExpirationTime, false, uint32ToBytes(3600)),
		})
		if err := cert.VerifyDetached(artifact, newPacket(TagSignature, sig), testNow); !errors.Is(err, ErrExpiredSignature) {
			t.Fatalf("signature expiry error = %v", err)
		}
	})
}

func TestEncryptionSubkeyCannotSign(t *testing.T) {
	primary := makeTestKey(t, 19, testKeyTime, PubKeyAlgoEd25519)
	subkey := makeTestKey(t, 20, testKeyTime, PubKeyAlgoEd25519)
	artifact := []byte("encryption subkey target")
	sig := makeDataSignature(t, subkey, artifact, testSigTime, signatureOptions{})

	for _, test := range []struct {
		name string
		opts certificateOptions
	}{
		{
			name: "encrypt-only hashed flags",
			opts: func() certificateOptions {
				o := defaultCertificateOptions()
				flags := uint8(KeyFlagEncryptComms)
				o.bindingFlags = &flags
				return o
			}(),
		},
		{
			name: "forged sign flag only in unhashed area",
			opts: func() certificateOptions {
				o := defaultCertificateOptions()
				flags := uint8(KeyFlagEncryptComms)
				o.bindingFlags = &flags
				forged := uint8(KeyFlagSign)
				o.unhashedBindingFlags = &forged
				return o
			}(),
		},
		{
			name: "no key flags",
			opts: func() certificateOptions {
				o := defaultCertificateOptions()
				o.bindingFlags = nil
				return o
			}(),
		},
	} {
		t.Run(test.name, func(t *testing.T) {
			certData := makeTestCertificate(t, primary, subkey, test.opts)
			cert, err := ParseCertificate(certData)
			if err != nil {
				t.Fatalf("ParseCertificate: %v", err)
			}
			if err := cert.VerifyDetached(artifact, newPacket(TagSignature, sig), testNow); !errors.Is(err, ErrInvalidBinding) {
				t.Fatalf("error = %v, want invalid binding", err)
			}
		})
	}
}

func TestSigningSubkeyRequiresBidirectionalBinding(t *testing.T) {
	primary := makeTestKey(t, 21, testKeyTime, PubKeyAlgoEd25519)
	subkey := makeTestKey(t, 22, testKeyTime, PubKeyAlgoEd25519)
	artifact := []byte("bidirectional binding target")
	sig := makeDataSignature(t, subkey, artifact, testSigTime, signatureOptions{})

	for _, test := range []struct {
		name string
		opts certificateOptions
	}{
		{
			name: "missing cross signature",
			opts: func() certificateOptions {
				o := defaultCertificateOptions()
				o.includeCross = false
				return o
			}(),
		},
		{
			name: "invalid cross signature",
			opts: func() certificateOptions {
				o := defaultCertificateOptions()
				o.badCross = true
				return o
			}(),
		},
	} {
		t.Run(test.name, func(t *testing.T) {
			certData := makeTestCertificate(t, primary, subkey, test.opts)
			cert, err := ParseCertificate(certData)
			if err != nil {
				t.Fatalf("ParseCertificate: %v", err)
			}
			if err := cert.VerifyDetached(artifact, newPacket(TagSignature, sig), testNow); !errors.Is(err, ErrInvalidBinding) {
				t.Fatalf("error = %v, want invalid binding", err)
			}
		})
	}

	separate := defaultCertificateOptions()
	separate.separateCross = true
	certData := makeTestCertificate(t, primary, subkey, separate)
	cert, err := ParseCertificate(certData)
	if err != nil {
		t.Fatalf("ParseCertificate separate cross: %v", err)
	}
	if err := cert.VerifyDetached(artifact, newPacket(TagSignature, sig), testNow); err != nil {
		t.Fatalf("separate valid cross signature rejected: %v", err)
	}
}

func TestOnlyUnhashedKeyFlagsRejectedAtParseTime(t *testing.T) {
	primary := makeTestKey(t, 23, testKeyTime, PubKeyAlgoEd25519)
	subkey := makeTestKey(t, 24, testKeyTime, PubKeyAlgoEd25519)
	opts := defaultCertificateOptions()
	opts.bindingFlags = nil
	forged := uint8(KeyFlagSign)
	opts.unhashedBindingFlags = &forged
	certData := makeTestCertificate(t, primary, subkey, opts)
	if _, err := ParseCertificate(certData); !errors.Is(err, ErrUnauthenticatedSubpacket) {
		t.Fatalf("error = %v, want unauthenticated subpacket", err)
	}
}

func TestMixedLiteralAndUnsignedTrailingPayloadRejected(t *testing.T) {
	primary := makeTestKey(t, 25, testKeyTime, PubKeyAlgoEd25519)
	subkey := makeTestKey(t, 26, testKeyTime, PubKeyAlgoEd25519)
	certData := makeTestCertificate(t, primary, subkey, defaultCertificateOptions())
	cert, err := ParseCertificate(certData)
	if err != nil {
		t.Fatalf("ParseCertificate: %v", err)
	}

	signed := []byte("signed payload")
	sigPacket := newPacket(TagSignature, makeDataSignature(t, subkey, signed, testSigTime, signatureOptions{}))
	firstLiteral := makeLiteralPacket(signed)
	secondLiteral := makeLiteralPacket([]byte("malicious extra payload"))

	tests := []struct {
		name    string
		message []byte
		is      error
	}{
		{
			name:    "two literal packets",
			message: append(append(cloneBytes(firstLiteral), secondLiteral...), sigPacket...),
			is:      ErrUnsignedPayload,
		},
		{
			name:    "extra packet outside signature",
			message: append(append(cloneBytes(firstLiteral), sigPacket...), newPacket(TagUserID, []byte("unsigned"))...),
			is:      ErrUnsignedPayload,
		},
		{
			name:    "trailing plaintext",
			message: append(append(cloneBytes(firstLiteral), sigPacket...), []byte("unsigned text")...),
			is:      ErrMalformedPacket,
		},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			_, _, err := ParseSignedMessage(test.message)
			if err == nil {
				t.Fatal("mixed/oversized payload was accepted")
			}
			if !errors.Is(err, test.is) {
				t.Fatalf("error = %v, want %v", err, test.is)
			}
			if _, err := cert.VerifyMessage(test.message, testNow); err == nil {
				t.Fatal("VerifyMessage accepted mixed/oversized payload")
			}
		})
	}
}

func TestSignaturePacketOverrunAndTrailingDataRejected(t *testing.T) {
	key := makeTestKey(t, 27, testKeyTime, PubKeyAlgoEd25519)
	artifact := []byte("bounded signature")
	body := makeDataSignature(t, key, artifact, testSigTime, signatureOptions{})

	hashedLenOverrun := cloneBytes(body)
	hashedLenOverrun[4] = 0xff
	hashedLenOverrun[5] = 0xff
	if _, err := ParseSignatureBody(hashedLenOverrun); !errors.Is(err, ErrTruncatedPacket) {
		t.Fatalf("hashed area overrun error = %v", err)
	}

	if _, err := ParseSignature(append(newPacket(TagSignature, body), []byte("trailing")...)); err == nil {
		t.Fatal("signature packet with trailing data was accepted")
	}
	if _, err := ParseSignature(newPacket(TagSignature, append(body, 0, 0))); !errors.Is(err, ErrMalformedPacket) {
		t.Fatalf("extra signature MPI error = %v", err)
	}
}
