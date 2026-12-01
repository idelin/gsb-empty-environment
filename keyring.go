package openpgp

import (
	"fmt"
	"time"
)

// UserID groups a User ID packet with its certification signatures.
type UserID struct {
	Packet     Packet
	ID         string
	Signatures []Signature
}

// Subkey groups a Public-Subkey packet with its binding signatures.
type Subkey struct {
	Packet     Packet
	Signatures []Signature
}

// Entity is one primary key and its directly associated material.
type Entity struct {
	Primary          Packet
	DirectSignatures []Signature
	UserIDs          []*UserID
	Subkeys          []*Subkey
}

// Keyring is a sequentially grouped binary public-key block.
type Keyring struct {
	Entities []*Entity
}

// ParseKeyring parses and groups a binary public-key block. It does not
// implicitly decide trust; call Entity.Validate for binding verification.
func ParseKeyring(data []byte, opts ...Option) (*Keyring, error) {
	packets, err := ParsePackets(data, opts...)
	if err != nil {
		return nil, err
	}
	return GroupKeyring(packets)
}

// GroupKeyring groups already-decoded packets into entities.
func GroupKeyring(packets []Packet) (*Keyring, error) {
	kr := &Keyring{}
	var entity *Entity
	var currentUserID *UserID
	var currentSubkey *Subkey

	for _, p := range packets {
		switch p.Tag {
		case TagPublicKey:
			if len(p.Body) < 1 || (p.Body[0] != 4 && p.Body[0] != 6) {
				return nil, ErrInvalidPublicKey
			}
			entity = &Entity{Primary: p}
			kr.Entities = append(kr.Entities, entity)
			currentUserID = nil
			currentSubkey = nil
		case TagCompressedData:
			return nil, fmt.Errorf("%w: compressed packet inside keyring", ErrInvalidPacket)
		case TagUserID:
			if entity == nil {
				return nil, fmt.Errorf("%w: user ID before primary key", ErrInvalidPacket)
			}
			currentUserID = &UserID{Packet: p, ID: string(p.Body)}
			entity.UserIDs = append(entity.UserIDs, currentUserID)
			currentSubkey = nil
		case TagPublicSubkey:
			if entity == nil {
				return nil, fmt.Errorf("%w: subkey before primary key", ErrInvalidPacket)
			}
			currentSubkey = &Subkey{Packet: p}
			entity.Subkeys = append(entity.Subkeys, currentSubkey)
			currentUserID = nil
		case TagSignature:
			if entity == nil {
				return nil, fmt.Errorf("%w: signature before primary key", ErrInvalidPacket)
			}
			sig, err := ParseSignaturePacket(p)
			if err != nil {
				return nil, err
			}
			switch {
			case currentSubkey != nil:
				currentSubkey.Signatures = append(currentSubkey.Signatures, *sig)
			case currentUserID != nil:
				currentUserID.Signatures = append(currentUserID.Signatures, *sig)
			default:
				entity.DirectSignatures = append(entity.DirectSignatures, *sig)
			}
		default:
			return nil, fmt.Errorf("%w: tag %s in keyring", ErrInvalidPacket, p.Tag)
		}
	}
	return kr, nil
}

// Validate verifies all subkey bindings in the keyring. It deliberately does
// not infer trust from unhashed subpackets.
func (kr *Keyring) Validate() error {
	if kr == nil {
		return ErrInvalidPublicKey
	}
	for i, entity := range kr.Entities {
		if err := entity.Validate(); err != nil {
			return fmt.Errorf("entity %d: %w", i, err)
		}
	}
	return nil
}

// Validate verifies every subkey binding in this entity.
func (e *Entity) Validate() error {
	if e == nil {
		return ErrInvalidPublicKey
	}
	primary, err := ParsePublicKey(e.Primary)
	if err != nil {
		return err
	}
	for i, sk := range e.Subkeys {
		subkey, err := ParsePublicKey(sk.Packet)
		if err != nil {
			return err
		}
		valid := false
		var lastErr error
		for j := range sk.Signatures {
			sig := &sk.Signatures[j]
			if sig.Type != SigTypeSubkeyBinding {
				continue
			}
			if err := validateSubkeyBinding(primary, subkey, sig, time.Now()); err != nil {
				lastErr = err
				continue
			}
			valid = true
			break
		}
		if !valid {
			if lastErr == nil {
				lastErr = ErrNotSubkeyBinding
			}
			return fmt.Errorf("subkey %d: %w", i, lastErr)
		}
	}
	return nil
}
