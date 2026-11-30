package tls13

import (
	"hash"
)

// TranscriptHash maintains the TLS 1.3 handshake transcript and implements the
// HelloRetryRequest "message_hash" folding rule from RFC 8446, Section 4.4.1.
type TranscriptHash struct {
	suite CipherSuite
	hash  hash.Hash

	messages [][]byte
	hrr      bool
	folded   bool

	clientHello1Hash []byte
}

// NewTranscriptHash creates an empty transcript for suite.
func NewTranscriptHash(suite CipherSuite) (*TranscriptHash, error) {
	h := suite.NewHash()
	if h == nil {
		return nil, ErrInvalidCipherSuite
	}
	return &TranscriptHash{suite: suite, hash: h}, nil
}

func (t *TranscriptHash) Suite() CipherSuite { return t.suite }

// AddHandshakeMessage adds one complete handshake message. On the first
// HelloRetryRequest, it automatically replaces the original ClientHello1 with:
//
//	message_hash = HandshakeType(254) || uint24(Hash.length) || Hash(ClientHello1)
//
// before adding the HelloRetryRequest itself.
func (t *TranscriptHash) AddHandshakeMessage(raw []byte) error {
	message, err := ParseHandshakeMessage(raw)
	if err != nil {
		return err
	}
	if message.Type == HandshakeTypeMessageHash {
		return protocolError(AlertUnexpectedMessage, ErrUnexpectedHandshake, "message_hash is synthetic and cannot be appended")
	}
	if message.Type == HandshakeTypeHelloRetryRequest {
		if t.hrr {
			return protocolError(AlertUnexpectedMessage, ErrUnexpectedHandshake, "second HelloRetryRequest")
		}
		if !t.folded {
			if err := t.FoldClientHello1(); err != nil {
				return err
			}
		} else if len(t.messages) != 1 || len(t.messages[0]) < 4 ||
			HandshakeType(t.messages[0][0]) != HandshakeTypeMessageHash {
			return protocolError(AlertUnexpectedMessage, ErrUnexpectedHandshake,
				"HelloRetryRequest arrived after the transcript advanced past ClientHello1")
		}
		t.hrr = true
	}
	_, _ = t.hash.Write(message.Raw)
	t.messages = append(t.messages, cloneBytes(message.Raw))
	return nil
}

// Add is an alias for AddHandshakeMessage.
func (t *TranscriptHash) Add(raw []byte) error {
	return t.AddHandshakeMessage(raw)
}

// FoldClientHello1 replaces the current one-message ClientHello transcript
// with the synthetic message_hash. It is normally called automatically when a
// HelloRetryRequest is added.
func (t *TranscriptHash) FoldClientHello1() error {
	if t.folded {
		return protocolError(AlertUnexpectedMessage, ErrUnexpectedHandshake, "ClientHello1 already folded")
	}
	if len(t.messages) != 1 || len(t.messages[0]) < 4 || HandshakeType(t.messages[0][0]) != HandshakeTypeClientHello {
		return protocolError(AlertUnexpectedMessage, ErrUnexpectedHandshake,
			"HelloRetryRequest requires a transcript containing only ClientHello1")
	}
	clientHello := t.messages[0]
	clientHelloHash := t.suite.NewHash()
	_, _ = clientHelloHash.Write(clientHello)
	t.clientHello1Hash = clientHelloHash.Sum(nil)

	syntheticBody := make([]byte, 0, 3+len(t.clientHello1Hash))
	syntheticBody = append(syntheticBody, uint24(len(t.clientHello1Hash))...)
	syntheticBody = append(syntheticBody, t.clientHello1Hash...)
	synthetic := MarshalHandshakeMessage(HandshakeTypeMessageHash, syntheticBody)

	t.hash.Reset()
	_, _ = t.hash.Write(synthetic)
	t.messages = [][]byte{synthetic}
	t.folded = true
	return nil
}

// HelloRetryRequestSeen reports whether a HelloRetryRequest has been added.
func (t *TranscriptHash) HelloRetryRequestSeen() bool { return t.hrr }

// ClientHello1Hash returns Hash(ClientHello1), or nil before folding.
func (t *TranscriptHash) ClientHello1Hash() []byte {
	return cloneBytes(t.clientHello1Hash)
}

// Hash returns Transcript-Hash(messages).
func (t *TranscriptHash) Hash() []byte {
	return t.hash.Sum(nil)
}

// Sum is an alias for Hash.
func (t *TranscriptHash) Sum() []byte { return t.Hash() }

// Len returns the number of messages currently in the transcript.
func (t *TranscriptHash) Len() int { return len(t.messages) }

// Messages returns a copy of the exact transcript inputs.
func (t *TranscriptHash) Messages() [][]byte {
	out := make([][]byte, len(t.messages))
	for i := range t.messages {
		out[i] = cloneBytes(t.messages[i])
	}
	return out
}

// Clone returns an independent copy.
func (t *TranscriptHash) Clone() (*TranscriptHash, error) {
	clone, err := NewTranscriptHash(t.suite)
	if err != nil {
		return nil, err
	}
	clone.hrr = t.hrr
	clone.folded = t.folded
	clone.clientHello1Hash = cloneBytes(t.clientHello1Hash)
	for _, message := range t.messages {
		_, _ = clone.hash.Write(message)
		clone.messages = append(clone.messages, cloneBytes(message))
	}
	return clone, nil
}

// MessageHash returns the synthetic message_hash handshake message for
// clientHello. It is useful for explicitly checking the HRR transcript rule.
func MessageHash(suite CipherSuite, clientHello []byte) ([]byte, error) {
	h := suite.NewHash()
	if h == nil {
		return nil, ErrInvalidCipherSuite
	}
	_, _ = h.Write(clientHello)
	digest := h.Sum(nil)
	body := append(uint24(len(digest)), digest...)
	return MarshalHandshakeMessage(HandshakeTypeMessageHash, body), nil
}
