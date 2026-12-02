package edhoc

import (
	"bytes"
	"fmt"
)

// TranscriptAudit exposes the exact protocol data used for transcript and
// identity binding checks. It contains no long-term private keys and no PRKs;
// MACs/signatures are included so a host can log or assert the chain without
// exposing session secrets.
type TranscriptAudit struct {
	Method        int
	SelectedSuite int
	SuitesI       []int

	Message1 []byte
	Message2 []byte
	Message3 []byte
	Message4 []byte

	HMessage1 []byte
	GX        []byte
	GY        []byte
	CI        ConnectionID
	CR        ConnectionID

	TH2 []byte
	TH3 []byte
	TH4 []byte

	Plaintext2 []byte
	Plaintext3 []byte
	Plaintext4 []byte

	IDCredR []byte
	IDCredI []byte
	CREDR   []byte
	CREDI   []byte

	MAC2       []byte
	MAC3       []byte
	Signature2 []byte
	Signature3 []byte

	NegotiationRounds int
	Verified          bool
}

// Clone returns a deep copy.
func (t TranscriptAudit) Clone() TranscriptAudit {
	out := t
	out.SuitesI = append([]int(nil), t.SuitesI...)
	out.Message1 = append([]byte(nil), t.Message1...)
	out.Message2 = append([]byte(nil), t.Message2...)
	out.Message3 = append([]byte(nil), t.Message3...)
	out.Message4 = append([]byte(nil), t.Message4...)
	out.HMessage1 = append([]byte(nil), t.HMessage1...)
	out.GX = append([]byte(nil), t.GX...)
	out.GY = append([]byte(nil), t.GY...)
	out.CI = t.CI.clone()
	out.CR = t.CR.clone()
	out.TH2 = append([]byte(nil), t.TH2...)
	out.TH3 = append([]byte(nil), t.TH3...)
	out.TH4 = append([]byte(nil), t.TH4...)
	out.Plaintext2 = append([]byte(nil), t.Plaintext2...)
	out.Plaintext3 = append([]byte(nil), t.Plaintext3...)
	out.Plaintext4 = append([]byte(nil), t.Plaintext4...)
	out.IDCredR = append([]byte(nil), t.IDCredR...)
	out.IDCredI = append([]byte(nil), t.IDCredI...)
	out.CREDR = append([]byte(nil), t.CREDR...)
	out.CREDI = append([]byte(nil), t.CREDI...)
	out.MAC2 = append([]byte(nil), t.MAC2...)
	out.MAC3 = append([]byte(nil), t.MAC3...)
	out.Signature2 = append([]byte(nil), t.Signature2...)
	out.Signature3 = append([]byte(nil), t.Signature3...)
	return out
}

// VerifyTranscript independently recomputes TH_2, TH_3, and TH_4 from the
// audited wire/plaintext/credential material and compares them to the values
// recorded during the handshake. It is suitable for a host-side audit log or a
// post-handshake consistency check.
func (t TranscriptAudit) VerifyTranscript(suite *CryptoSuite) error {
	if suite == nil {
		return fmt.Errorf("%w: nil cipher suite", ErrUnsupportedSuite)
	}
	if len(t.Message1) == 0 || len(t.GY) == 0 || len(t.Plaintext2) == 0 || len(t.CREDR) == 0 {
		return fmt.Errorf("%w: incomplete TH_2/TH_3 audit material", ErrTranscriptMismatch)
	}
	th2, err := ComputeTH2(suite, t.Message1, t.GY)
	if err != nil {
		return err
	}
	if !bytes.Equal(th2, t.TH2) {
		return fmt.Errorf("%w: TH_2 mismatch", ErrTranscriptMismatch)
	}
	th3, err := ComputeTH3(suite, th2, t.Plaintext2, t.CREDR)
	if err != nil {
		return err
	}
	if !bytes.Equal(th3, t.TH3) {
		return fmt.Errorf("%w: TH_3 mismatch", ErrTranscriptMismatch)
	}
	if len(t.Plaintext3) == 0 || len(t.CREDI) == 0 {
		return fmt.Errorf("%w: incomplete TH_4 audit material", ErrTranscriptMismatch)
	}
	th4, err := ComputeTH4(suite, th3, t.Plaintext3, t.CREDI)
	if err != nil {
		return err
	}
	if !bytes.Equal(th4, t.TH4) {
		return fmt.Errorf("%w: TH_4 mismatch", ErrTranscriptMismatch)
	}
	if len(t.HMessage1) != 0 && !bytes.Equal(t.HMessage1, suiteHash(suite, t.Message1)) {
		return fmt.Errorf("%w: H(message_1) mismatch", ErrTranscriptMismatch)
	}
	return nil
}

func (t *TranscriptAudit) resetRound() {
	if t == nil {
		return
	}
	t.Message2 = nil
	t.Message3 = nil
	t.Message4 = nil
	t.HMessage1 = nil
	t.GX = nil
	t.GY = nil
	t.CI = ConnectionID{}
	t.CR = ConnectionID{}
	t.TH2 = nil
	t.TH3 = nil
	t.TH4 = nil
	t.Plaintext2 = nil
	t.Plaintext3 = nil
	t.Plaintext4 = nil
	t.IDCredR = nil
	t.IDCredI = nil
	t.CREDR = nil
	t.CREDI = nil
	t.MAC2 = nil
	t.MAC3 = nil
	t.Signature2 = nil
	t.Signature3 = nil
	t.Verified = false
}
