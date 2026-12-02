package usm

import (
	"bytes"
	"crypto/md5"
	"crypto/sha1"
	"crypto/sha256"
	"encoding/hex"
	"hash"
	"testing"
)

func mustHex(t *testing.T, value string) []byte {
	t.Helper()
	decoded, err := hex.DecodeString(value)
	if err != nil {
		t.Fatalf("decode hex %q: %v", value, err)
	}
	return decoded
}

func assertHex(t *testing.T, got []byte, want string) {
	t.Helper()
	if gotHex := hex.EncodeToString(got); gotHex != want {
		t.Fatalf("hex mismatch:\n got %s\nwant %s", gotHex, want)
	}
}

func TestRFC3414PasswordExtensionAndLocalizationVectors(t *testing.T) {
	engineID := mustHex(t, "000000000000000000000002")
	password := "maplesyrup"

	md5Ku := RFC3414PasswordKey(password, md5.New)
	assertHex(t, md5Ku, "9faf3283884e92834ebc9847d8edd963")
	md5Kul := LocalizeKey(md5Ku, engineID, md5.New)
	assertHex(t, md5Kul, "526f5eed9fcce26f8964c2930787d82b")

	sha1Ku := RFC3414PasswordKey(password, sha1.New)
	assertHex(t, sha1Ku, "9fb5cc0381497b3793528939ff788d5d79145211")
	sha1Kul := LocalizeKey(sha1Ku, engineID, sha1.New)
	assertHex(t, sha1Kul, "6695febc9288e36282235fc7151f128497b38f3f")

	sha256Ku := PasswordToKeySHA256(password)
	assertHex(t, sha256Ku, "ab51014d1e077f6017df2b12bee5f5aa72993177e9bb569c4dff5a4ca0b4afac")
	sha256Kul := DeriveLocalizedKeySHA256(password, engineID)
	assertHex(t, sha256Kul, "8982e0e549e866db361a6b625d84cccc11162d453ee8ce3a6445c2d6776f0f8b")

	plainEnvelope := sha256.New()
	plainEnvelope.Write(sha256Ku)
	plainEnvelope.Write(engineID)
	plainEnvelope.Write(sha256Ku)
	assertHex(t, plainEnvelope.Sum(nil), "8982e0e549e866db361a6b625d84cccc11162d453ee8ce3a6445c2d6776f0f8b")
}

func TestHMACSHA256KnownVector(t *testing.T) {
	key := bytes.Repeat([]byte{0x0b}, 20)
	mac := HMACSHA256(key, []byte("Hi There"))
	assertHex(t, mac, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7")
}

func TestHMACSHA256EngineIDLocalizationVariantVector(t *testing.T) {
	engineID := mustHex(t, "000000000000000000000002")
	ku := PasswordToKeySHA256("maplesyrup")
	assertHex(t, LocalizeKeyHMACSHA256(ku, engineID),
		"0ca10540de4d8cc8594c2d8c1fda386715fd2917db6df8df0807a92afccb6bef")
	assertHex(t, DeriveLocalizedKeyHMACSHA256("maplesyrup", engineID),
		"0ca10540de4d8cc8594c2d8c1fda386715fd2917db6df8df0807a92afccb6bef")
}

func TestPasswordExpansionLengthAndDeterminism(t *testing.T) {
	first := RFC3414PasswordKey("ops-password", sha256.New)
	second := RFC3414PasswordKey("ops-password", func() hash.Hash { return sha256.New() })
	if !bytes.Equal(first, second) {
		t.Fatal("password derivation is not deterministic")
	}
	if len(first) != sha256.Size {
		t.Fatalf("Ku length = %d, want %d", len(first), sha256.Size)
	}

	oneBytePassword := RFC3414PasswordKey("a", sha256.New)
	reference := sha256.Sum256(bytes.Repeat([]byte("a"), PasswordExpansionOctets))
	if !bytes.Equal(oneBytePassword, reference[:]) {
		t.Fatal("one-byte password repetition does not fill exactly 1 MiB")
	}
}
