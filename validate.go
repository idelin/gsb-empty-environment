package kerberos

import "fmt"

// Equal reports whether two principal names have the same type and component
// sequence.
func (p PrincipalName) Equal(other PrincipalName) bool {
	if p.NameType != other.NameType || len(p.NameString) != len(other.NameString) {
		return false
	}
	for i := range p.NameString {
		if p.NameString[i] != other.NameString[i] {
			return false
		}
	}
	return true
}

// ValidateKDCResponse binds a decrypted EncASRepPart/EncTGSRepPart to its
// outer KDC reply, checks the request nonce, and applies the ticket time
// policy.  It does not decrypt the reply's encrypted part; callers must do so
// and pass the parsed plaintext.
func ValidateKDCResponse(reply *KDCReply, encryptedPart *EncKDCRepPart, expectedNonce uint32, policy TicketPolicy) error {
	if reply == nil || encryptedPart == nil {
		return fmt.Errorf("%w: nil KDC reply or encrypted part", ErrInvalidMessage)
	}
	if reply.Pvno != 5 {
		return fmt.Errorf("%w: pvno is %d", ErrInvalidMessage, reply.Pvno)
	}
	expectedApplication := 0
	switch reply.MsgType {
	case MessageTypeASReply:
		expectedApplication = ApplicationEncASRepPart
	case MessageTypeTGSReply:
		expectedApplication = ApplicationEncTGSRepPart
	default:
		return fmt.Errorf("%w: unsupported KDC msg-type %d", ErrInvalidMessage, reply.MsgType)
	}
	if encryptedPart.Application != 0 && encryptedPart.Application != expectedApplication {
		return fmt.Errorf("%w: encrypted part APPLICATION %d does not match msg-type %d",
			ErrInvalidMessage, encryptedPart.Application, reply.MsgType)
	}
	if err := encryptedPart.ValidateNonce(expectedNonce); err != nil {
		return err
	}
	if !encryptedPart.SName.Equal(reply.Ticket.SName) || encryptedPart.SRealm != reply.Ticket.Realm {
		return fmt.Errorf("%w: encrypted reply service identity does not match Ticket", ErrInvalidMessage)
	}
	return encryptedPart.Validate(policy)
}
