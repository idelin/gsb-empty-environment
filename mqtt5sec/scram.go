package mqtt5sec

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"errors"
	"fmt"
	"strconv"
	"strings"
)

// SCRAMSHA256 is the MQTT enhanced-authentication method name.
const SCRAMSHA256 = "SCRAM-SHA-256"

var (
	// ErrSCRAMMalformed marks an unparseable or attribute-violating SCRAM msg.
	ErrSCRAMMalformed = errors.New("mqtt5sec: malformed SCRAM message")
	// ErrSCRAMProof rejects a client proof that fails HMAC verification.
	ErrSCRAMProof = errors.New("mqtt5sec: SCRAM client proof verification failed")
	// ErrSCRAMNonce rejects a nonce not bound to the server nonce.
	ErrSCRAMNonce = errors.New("mqtt5sec: SCRAM nonce mismatch")
	// ErrSCRAMSalt rejects a salt that differs from the stored credential.
	ErrSCRAMSalt = errors.New("mqtt5sec: SCRAM salt mismatch")
	// ErrUnknownUser is returned when no credential exists for a username.
	ErrUnknownUser = errors.New("mqtt5sec: unknown user")
)

const defaultIterations = 4096

// sha256Size is the output length of HMAC-SHA-256.
const sha256Size = sha256.Size

func hMAC(key, data []byte) []byte {
	mac := hmac.New(sha256.New, key)
	mac.Write(data)
	return mac.Sum(nil)
}

func hashSHA256(data []byte) []byte {
	sum := sha256.Sum256(data)
	return sum[:]
}

// xorBytes sets d = a XOR b for min(len(a), len(b)) bytes.
func xorBytes(a, b []byte) []byte {
	out := make([]byte, len(a))
	for i := range a {
		out[i] = a[i] ^ b[i]
	}
	return out
}

// pbkdf2HMACSHA256 derives a key per RFC 2898 with HMAC-SHA-256 as PRF.
func pbkdf2HMACSHA256(password, salt []byte, iterations, keyLen int) []byte {
	prf := hmac.New(sha256.New, password)
	hashLen := prf.Size()
	numBlocks := (keyLen + hashLen - 1) / hashLen

	var buf [4]byte
	dk := make([]byte, 0, numBlocks*hashLen)
	U := make([]byte, hashLen)
	for block := 1; block <= numBlocks; block++ {
		prf.Reset()
		prf.Write(salt)
		buf[0] = byte(block >> 24)
		buf[1] = byte(block >> 16)
		buf[2] = byte(block >> 8)
		buf[3] = byte(block)
		prf.Write(buf[:])
		T := prf.Sum(nil)
		copy(U, T)

		for n := 2; n <= iterations; n++ {
			prf.Reset()
			prf.Write(U)
			U = prf.Sum(U[:0])
			for x := range T {
				T[x] ^= U[x]
			}
		}
		dk = append(dk, T...)
	}
	return dk[:keyLen]
}

// parseAttrs parses "k=v,k2=v2" SCRAM attribute pairs.
func parseAttrs(msg string) (map[string]string, error) {
	out := map[string]string{}
	for _, part := range strings.Split(msg, ",") {
		if part == "" {
			return nil, fmt.Errorf("%w: empty attribute", ErrSCRAMMalformed)
		}
		kv := strings.SplitN(part, "=", 2)
		if len(kv) != 2 {
			return nil, fmt.Errorf("%w: attribute %q", ErrSCRAMMalformed, part)
		}
		if _, exists := out[kv[0]]; exists {
			return nil, fmt.Errorf("%w: duplicate attribute %q", ErrSCRAMMalformed, kv[0])
		}
		out[kv[0]] = kv[1]
	}
	return out, nil
}

// saslNameEscape/unescape implement RFC 5802 section 5.1.
func saslNameEscape(s string) string {
	s = strings.ReplaceAll(s, "=", "=3D")
	s = strings.ReplaceAll(s, ",", "=2C")
	return s
}

func saslNameUnescape(s string) (string, error) {
	var b strings.Builder
	for i := 0; i < len(s); i++ {
		if s[i] != '=' {
			b.WriteByte(s[i])
			continue
		}
		if i+3 > len(s) {
			return "", fmt.Errorf("%w: bad escape", ErrSCRAMMalformed)
		}
		switch s[i+1 : i+3] {
		case "2C":
			b.WriteByte(',')
		case "3D":
			b.WriteByte('=')
		default:
			return "", fmt.Errorf("%w: bad escape", ErrSCRAMMalformed)
		}
		i += 2
	}
	return b.String(), nil
}

// ClientFirst is a parsed client-first message "n,,n=<name>,r=<nonce>".
type ClientFirst struct {
	GS2Header   string
	Username    string
	ClientNonce string
	Bare        string // "n=...,r=..."
}

func parseClientFirst(data string) (*ClientFirst, error) {
	// GS2 header must be the channel-binding flag plus authzid: "n,,".
	if !strings.HasPrefix(data, "n,,") {
		return nil, fmt.Errorf("%w: GS2 header must be n,, (channel binding unsupported)",
			ErrSCRAMMalformed)
	}
	bare := data[len("n,,"):]
	attrs, err := parseAttrs(bare)
	if err != nil {
		return nil, err
	}
	name, ok := attrs["n"]
	if !ok {
		return nil, fmt.Errorf("%w: missing n attribute", ErrSCRAMMalformed)
	}
	nonce, ok := attrs["r"]
	if !ok || nonce == "" {
		return nil, fmt.Errorf("%w: missing r attribute", ErrSCRAMMalformed)
	}
	username, err := saslNameUnescape(name)
	if err != nil {
		return nil, err
	}
	return &ClientFirst{
		GS2Header:   "n,,",
		Username:    username,
		ClientNonce: nonce,
		Bare:        bare,
	}, nil
}

// ClientFinal is a parsed client-final message.
type ClientFinal struct {
	ChannelBinding string // base64 of GS2 header
	Nonce          string
	Proof          []byte
	MessageWOP     string // "c=...,r=..." without ",p=..."
}

func parseClientFinal(data string) (*ClientFinal, error) {
	// Split off the proof attribute (always last in well-formed messages).
	idx := strings.LastIndex(data, ",p=")
	if idx < 0 {
		return nil, fmt.Errorf("%w: missing proof", ErrSCRAMMalformed)
	}
	proofB64 := data[idx+len(",p="):]
	proof, err := base64.StdEncoding.DecodeString(proofB64)
	if err != nil {
		return nil, fmt.Errorf("%w: proof base64: %v", ErrSCRAMMalformed, err)
	}
	attrs, err := parseAttrs(data[:idx])
	if err != nil {
		return nil, err
	}
	cb, ok := attrs["c"]
	if !ok {
		return nil, fmt.Errorf("%w: missing c attribute", ErrSCRAMMalformed)
	}
	nonce, ok := attrs["r"]
	if !ok || nonce == "" {
		return nil, fmt.Errorf("%w: missing r attribute", ErrSCRAMMalformed)
	}
	return &ClientFinal{
		ChannelBinding: cb,
		Nonce:          nonce,
		Proof:          proof,
		MessageWOP:     data[:idx],
	}, nil
}

func b64(b []byte) string { return base64.StdEncoding.EncodeToString(b) }

// VerifyServerSignature checks the server-final "v=<sig>" against the
// expected ServerKey-based signature for the given auth message. It returns
// ErrSCRAMProof on mismatch and may be used by a client-side host.
func VerifyServerSignature(serverFinal, authMessage string, serverKey []byte) error {
	attrs, err := parseAttrs(serverFinal)
	if err != nil {
		return err
	}
	sigB64, ok := attrs["v"]
	if !ok {
		return fmt.Errorf("%w: missing verifier", ErrSCRAMMalformed)
	}
	sig, err := base64.StdEncoding.DecodeString(sigB64)
	if err != nil {
		return fmt.Errorf("%w: verifier base64: %v", ErrSCRAMMalformed, err)
	}
	expected := hMAC(serverKey, []byte(authMessage))
	if !hmac.Equal(sig, expected) {
		return ErrSCRAMProof
	}
	return nil
}

// VerifySalt compares a candidate raw salt against the stored credential salt.
func VerifySalt(storedSalt, candidate []byte) error {
	if !hmac.Equal(storedSalt, candidate) {
		return ErrSCRAMSalt
	}
	return nil
}

func parseServerFirst(data string, wantNonce string) (salt []byte, iterations int, err error) {
	attrs, perr := parseAttrs(data)
	if perr != nil {
		return nil, 0, perr
	}
	if attrs["r"] != wantNonce {
		return nil, 0, ErrSCRAMNonce
	}
	salt, err = base64.StdEncoding.DecodeString(attrs["s"])
	if err != nil {
		return nil, 0, fmt.Errorf("%w: salt base64: %v", ErrSCRAMMalformed, err)
	}
	iterations, err = strconv.Atoi(attrs["i"])
	if err != nil || iterations <= 0 {
		return nil, 0, fmt.Errorf("%w: iteration count", ErrSCRAMMalformed)
	}
	return salt, iterations, nil
}

func randomNonce(n int) (string, error) {
	b := make([]byte, n)
	if _, err := rand.Read(b); err != nil {
		return "", err
	}
	return base64.RawURLEncoding.EncodeToString(b), nil
}
