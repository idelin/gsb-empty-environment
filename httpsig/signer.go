package httpsig

import (
	"encoding/base64"
	"fmt"
)

// SignParams are the RFC 9421 signature parameters for one label.
type SignParams struct {
	KeyID   string
	Alg     Algorithm
	Created int64 // Unix seconds; 0 omits created
	Expires int64 // Unix seconds; 0 omits expires
	Nonce   string
	Tag     string
	// Extra appends additional outer parameters after the standard ones.
	Extra []SFParam
}

// SignResult is the output of SignMessage.
type SignResult struct {
	Label          string
	SignatureInput string // header field value without the "Signature-Input:" name
	Signature      string // header field value without the "Signature:" name
	Base           []byte
	SignatureBytes []byte
}

// BuildSignatureParams assembles the ordered outer signature parameters in
// the canonical order used by the helper signer.
func BuildSignatureParams(params SignParams) []SFParam {
	out := make([]SFParam, 0, 8+len(params.Extra))
	if params.Created != 0 {
		out = append(out, SFParam{Key: "created", Value: params.Created})
	}
	if params.Expires != 0 {
		out = append(out, SFParam{Key: "expires", Value: params.Expires})
	}
	if params.Nonce != "" {
		out = append(out, SFParam{Key: "nonce", Value: params.Nonce})
	}
	out = append(out, SFParam{Key: "keyid", Value: params.KeyID})
	out = append(out, SFParam{Key: "alg", Value: string(params.Alg)})
	if params.Tag != "" {
		out = append(out, SFParam{Key: "tag", Value: params.Tag})
	}
	out = append(out, params.Extra...)
	return out
}

// SignMessage builds the RFC 9421 Signature-Input and Signature header
// values for one label over msg and components, signs the canonical base
// with sign (default StdlibSign), and returns the ready-to-send field
// values. It is the reference signing counterpart to Verifier and is used
// by the package tests and by gateway components that also originate
// signatures.
func SignMessage(
	msg *Message,
	label string,
	components []Component,
	params SignParams,
	key any,
	sign SignFunc,
) (*SignResult, error) {
	if label == "" {
		return nil, fmt.Errorf("httpsig: sign label is required")
	}
	if params.KeyID == "" {
		return nil, fmt.Errorf("httpsig: sign keyid is required")
	}
	if params.Alg == "" {
		return nil, fmt.Errorf("httpsig: sign alg is required")
	}
	if sign == nil {
		sign = StdlibSign
	}

	signatureParams := BuildSignatureParams(params)
	base, items, err := buildBaseFromComponents(components, signatureParams, msg)
	if err != nil {
		return nil, err
	}
	signature, err := sign(params.Alg, key, base)
	if err != nil {
		return nil, fmt.Errorf("httpsig: signing: %w", err)
	}

	inner := SFInnerList{Items: items, Params: signatureParams}
	innerText, err := SerializeInnerList(inner)
	if err != nil {
		return nil, err
	}
	inputHeader := label + "=" + innerText
	signatureHeader := label + "=:" + base64.StdEncoding.EncodeToString(signature) + ":"

	return &SignResult{
		Label:          label,
		SignatureInput: inputHeader,
		Signature:      signatureHeader,
		Base:           base,
		SignatureBytes: signature,
	}, nil
}
