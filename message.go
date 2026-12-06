package gdoi

import (
	"encoding/binary"
)

// ParseGroupKeyPull parses a GROUPKEY-PULL response. Both a bare GDOI payload
// chain and a complete ISAKMP header plus payload chain are accepted.
func ParseGroupKeyPull(data []byte) (*PullMessage, error) {
	payloads, header, err := parseMessageChain(data, ExchangeGroupKeyPull, PayloadSA)
	if err != nil {
		return nil, err
	}
	if len(payloads) == 0 || payloads[0].Type != PayloadSA {
		return nil, wrap(ErrMalformed, "GROUPKEY-PULL response must start with SA")
	}
	parsed, err := populateMessage(data, payloads, header)
	if err != nil {
		return nil, err
	}
	if parsed.SA == nil || parsed.KD == nil {
		return nil, wrap(ErrMalformed, "GROUPKEY-PULL response requires SA and KD")
	}
	return &PullMessage{
		RAW: parsed.RAW, Header: parsed.Header, Payloads: parsed.Payloads,
		SA: parsed.SA, SAKEK: parsed.SAKEK, SATEKs: parsed.SATEKs,
		KD: parsed.KD, SEQ: parsed.SEQ, ID: parsed.ID, SIG: parsed.SIG,
		Hash: parsed.Hash, SignedBytes: parsed.SignedBytes,
		SIGOffset: parsed.SIGOffset, HashOffset: parsed.HashOffset,
	}, nil
}

// ParseGroupKeyPush parses a GROUPKEY-PUSH message. The parser validates the
// payload framing and singleton cardinality; cryptographic and policy checks
// are performed by Validator.
func ParseGroupKeyPush(data []byte) (*PushMessage, error) {
	payloads, header, err := parseMessageChain(data, ExchangeGroupKeyPush, PayloadSEQ)
	if err != nil {
		return nil, err
	}
	if len(payloads) < 2 || payloads[0].Type != PayloadSEQ || payloads[1].Type != PayloadSA {
		return nil, wrap(ErrMalformed, "GROUPKEY-PUSH must start with SEQ followed by SA")
	}
	parsed, err := populateMessage(data, payloads, header)
	if err != nil {
		return nil, err
	}
	if parsed.SA == nil || parsed.KD == nil || parsed.SEQ == nil {
		return nil, wrap(ErrMalformed, "GROUPKEY-PUSH requires SA, KD, and SEQ")
	}
	if !lastPayloadIs(payloads, PayloadSIG) {
		return nil, wrap(ErrMalformed, "GROUPKEY-PUSH SIG payload must be last")
	}
	if parsed.ID == nil {
		return nil, wrap(ErrGroupMismatch, "GROUPKEY-PUSH has no Group ID payload")
	}
	return &PushMessage{
		RAW: parsed.RAW, Header: parsed.Header, Payloads: parsed.Payloads,
		SA: parsed.SA, SAKEK: parsed.SAKEK, SATEKs: parsed.SATEKs,
		KD: parsed.KD, SEQ: parsed.SEQ, ID: parsed.ID, SIG: parsed.SIG,
		Hash: parsed.Hash, SignedBytes: parsed.SignedBytes,
		SIGOffset: parsed.SIGOffset, HashOffset: parsed.HashOffset,
	}, nil
}

// ParsePullResponse is an alias for ParseGroupKeyPull.
func ParsePullResponse(data []byte) (*GroupKeyPull, error) {
	return ParseGroupKeyPull(data)
}

// ParsePush is an alias for ParseGroupKeyPush.
func ParsePush(data []byte) (*GroupKeyPush, error) {
	return ParseGroupKeyPush(data)
}

type parsedParts struct {
	RAW         []byte
	Header      *ISAKMPHeader
	Payloads    []Payload
	SA          *Payload
	SAKEK       *SAKEK
	SATEKs      []*SATEK
	KD          *KeyDownload
	SEQ         *SEQPayload
	ID          *IDPayload
	SIG         *SIGPayload
	Hash        []byte
	SignedBytes []byte
	SIGOffset   int
	HashOffset  int
}

func populateMessage(raw []byte, payloads []Payload, header *ISAKMPHeader) (*parsedParts, error) {
	p := &parsedParts{
		RAW: raw, Header: header, Payloads: payloads, SIGOffset: -1, HashOffset: -1,
	}
	var sawSIG bool
	for i, pl := range payloads {
		switch pl.Type {
		case PayloadSA:
			if p.SA != nil {
				return nil, wrap(ErrMalformed, "duplicate SA payload")
			}
			cp := pl
			p.SA = &cp
		case PayloadSAK:
			if p.SAKEK != nil {
				return nil, wrap(ErrMalformed, "duplicate SA KEK payload")
			}
			sak, err := parseSAKEK(pl.Body)
			if err != nil {
				return nil, err
			}
			p.SAKEK = sak
		case PayloadSAT:
			tek, err := parseSATEK(pl.Body)
			if err != nil {
				return nil, err
			}
			p.SATEKs = append(p.SATEKs, tek)
		case PayloadKD:
			if p.KD != nil {
				return nil, wrap(ErrMalformed, "duplicate KD payload")
			}
			kd, err := parseKeyDownload(pl.Body)
			if err != nil {
				return nil, err
			}
			p.KD = kd
		case PayloadSEQ:
			if p.SEQ != nil {
				return nil, wrap(ErrMalformed, "duplicate SEQ payload")
			}
			if len(pl.Body) != 4 {
				return nil, wrap(ErrMalformed, "SEQ payload length is %d, want 4", len(pl.Body))
			}
			p.SEQ = &SEQPayload{Number: binary.BigEndian.Uint32(pl.Body)}
		case PayloadID:
			if p.ID != nil {
				return nil, wrap(ErrMalformed, "duplicate ID payload")
			}
			id, err := parseIDPayload(pl.Body)
			if err != nil {
				return nil, err
			}
			p.ID = id
		case PayloadHash:
			if p.Hash != nil {
				return nil, wrap(ErrMalformed, "duplicate HASH payload")
			}
			if len(pl.Body) == 0 {
				return nil, wrap(ErrMalformed, "empty HASH payload")
			}
			p.Hash = append([]byte(nil), pl.Body...)
			p.HashOffset = pl.Offset
		case PayloadSIG:
			if p.SIG != nil {
				return nil, wrap(ErrMalformed, "duplicate SIG payload")
			}
			sig, err := parseSIGPayload(pl.Body)
			if err != nil {
				return nil, err
			}
			p.SIG = sig
			p.SIGOffset = pl.Offset
			sawSIG = true
		case PayloadGAP:
			// Group Associated Policy is syntactically opaque to this package.
		default:
			return nil, wrap(ErrUnsupported, "payload %s", pl.Type)
		}
		if sawSIG && i != len(payloads)-1 {
			return nil, wrap(ErrMalformed, "payloads follow SIG")
		}
	}
	if p.SIG != nil {
		p.SignedBytes = append([]byte(nil), raw[:p.SIGOffset]...)
	}
	return p, nil
}

func parseSIGPayload(body []byte) (*SIGPayload, error) {
	if len(body) < 4 {
		return nil, wrap(ErrMalformed, "SIG payload too short")
	}
	n := int(binary.BigEndian.Uint16(body[2:4]))
	if n == 0 || n > len(body)-4 {
		return nil, wrap(ErrMalformed, "invalid SIG length %d", n)
	}
	if n != len(body)-4 {
		return nil, wrap(ErrMalformed, "SIG payload contains trailing octets")
	}
	return &SIGPayload{Type: body[0], Data: append([]byte(nil), body[4:4+n]...)}, nil
}

// NewSAPayload builds an empty RFC 6407 SA container. SA KEK/TEK payloads
// immediately follow it in the Next Payload chain.
func NewSAPayload() Payload {
	return Payload{Type: PayloadSA, Body: nil}
}

// NewSIGPayloadFromDER is a convenience helper.
func NewSIGPayloadFromDER(signature []byte) Payload {
	return NewSIGPayload(signature)
}
