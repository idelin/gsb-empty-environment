package dhcpv6

import (
	"errors"
	"fmt"
	"net/netip"
	"sort"
	"time"
)

type clientIA struct {
	Kind IAType
	IANA *IANA
	IAPD *IAPD
}

func (ia clientIA) iaid() uint32 {
	if ia.Kind == IATypeNA {
		return ia.IANA.IAID
	}
	return ia.IAPD.IAID
}

func (s *Server) HandleMessage(data []byte) (*Message, error) {
	message, err := ParseMessage(data)
	if err != nil {
		return nil, err
	}
	return s.Handle(message)
}

func (s *Server) HandlePacket(data []byte) (*Message, error) {
	return s.HandleMessage(data)
}

func (s *Server) Handle(message *Message) (*Message, error) {
	if s == nil {
		return nil, ErrInvalidMessage
	}
	if message == nil {
		return nil, fmt.Errorf("%w: nil message", ErrInvalidMessage)
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	now := s.now()
	s.cleanupLocked(now)

	clientOption, err := requireSingleOption(message.Options, OptionClientID)
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrMissingClientID, err)
	}
	if len(clientOption.Data) == 0 {
		return nil, fmt.Errorf("%w: empty Client Identifier", ErrMissingClientID)
	}
	clientID := append([]byte(nil), clientOption.Data...)
	rapid, err := message.HasRapidCommit()
	if err != nil {
		return nil, err
	}

	switch message.Type {
	case MessageSolicit, MessageConfirm, MessageRebind:
		if err := checkNoOption(message.Options, OptionServerID); err != nil {
			return nil, fmt.Errorf("%w: %v", ErrUnexpectedServerID, err)
		}
	case MessageRequest, MessageRenew, MessageRelease, MessageDecline:
		serverOption, err := requireSingleOption(message.Options, OptionServerID)
		if err != nil {
			return nil, fmt.Errorf("%w: %v", ErrMissingServerID, err)
		}
		if !sameDUID(serverOption.Data, s.serverDUID) {
			return nil, ErrServerIDMismatch
		}
	default:
		return nil, fmt.Errorf("%w: %s", ErrUnsupportedMessage, message.Type)
	}

	if rapid && message.Type != MessageSolicit {
		return nil, fmt.Errorf("%w: Rapid Commit is valid only in Solicit", ErrInvalidMessage)
	}
	ias, err := parseClientIAs(message.Options)
	if err != nil {
		return nil, err
	}

	switch message.Type {
	case MessageSolicit:
		return s.handleSolicitLocked(message, clientID, ias, rapid, now)
	case MessageRequest:
		return s.handleRequestLocked(message, clientID, ias, now)
	case MessageRenew, MessageRebind:
		return s.handleRenewLocked(message, clientID, ias, now)
	case MessageRelease:
		return s.handleReleaseLocked(message, clientID, ias, now)
	case MessageDecline:
		return s.handleDeclineLocked(message, clientID, ias, now)
	case MessageConfirm:
		return s.handleConfirmLocked(message, clientID), nil
	default:
		return nil, fmt.Errorf("%w: %s", ErrUnsupportedMessage, message.Type)
	}
}

func (s *Server) Process(message *Message) (*Message, error) {
	return s.Handle(message)
}

func parseClientIAs(options Options) ([]clientIA, error) {
	var result []clientIA
	for _, option := range options {
		var ia clientIA
		switch option.Code {
		case OptionIANA:
			decoded, decodeErr := DecodeIANA(option.Data)
			if decodeErr != nil {
				return nil, decodeErr
			}
			ia = clientIA{Kind: IATypeNA, IANA: &decoded}
		case OptionIAPD:
			decoded, decodeErr := DecodeIAPD(option.Data)
			if decodeErr != nil {
				return nil, decodeErr
			}
			ia = clientIA{Kind: IATypePD, IAPD: &decoded}
		default:
			continue
		}
		result = append(result, ia)
	}
	seen := make(map[offerKey]struct{})
	for _, ia := range result {
		key := offerKey{LeaseKey: LeaseKey{IAID: ia.iaid()}, Kind: ia.Kind}
		if _, exists := seen[key]; exists {
			return nil, fmt.Errorf("%w: duplicate %s with IAID %d", ErrInvalidOption, ia.Kind, ia.iaid())
		}
		seen[key] = struct{}{}
	}
	return result, nil
}

func (s *Server) replyFor(request *Message, clientID []byte, messageType MessageType) *Message {
	return &Message{
		Type:          messageType,
		TransactionID: request.TransactionID,
		Options: Options{
			NewClientIDOption(clientID),
			NewServerIDOption(s.serverDUID),
		},
	}
}

func (s *Server) handleSolicitLocked(message *Message, clientID []byte, ias []clientIA, rapidRequested bool, now time.Time) (*Message, error) {
	commit := rapidRequested && s.rapidCommit
	replyType := MessageAdvertise
	if commit {
		replyType = MessageReply
	}
	reply := s.replyFor(message, clientID, replyType)
	if commit {
		reply.Options.Add(NewRapidCommitOption())
	}
	for _, ia := range ias {
		key := NewLeaseKey(clientID, ia.iaid())
		if ia.Kind == IATypeNA {
			lease, err := s.offerAddressLocked(key, clientID, ia.IANA, now)
			if err != nil {
				reply.Options.Add(mustIANAOption(IANA{
					IAID:   ia.iaid(),
					Status: statusForAddressError(err),
				}))
				continue
			}
			if commit {
				committed, commitErr := s.commitAddressOfferLocked(key, clientID, lease, now)
				if commitErr != nil {
					if offer := s.offers[offerKey{LeaseKey: key, Kind: IATypeNA}]; offer != nil {
						s.releaseOfferLocked(offer)
						delete(s.offers, offerKey{LeaseKey: key, Kind: IATypeNA})
					}
					reply.Options.Add(mustIANAOption(IANA{
						IAID:   ia.iaid(),
						Status: statusForAddressError(commitErr),
					}))
					continue
				}
				lease = committed
				delete(s.offers, offerKey{LeaseKey: key, Kind: IATypeNA})
			}
			reply.Options.Add(mustIANAOption(s.ianaForLease(lease)))
		} else {
			lease, err := s.offerPrefixLocked(key, clientID, ia.IAPD, now)
			if err != nil {
				reply.Options.Add(mustIAPDOption(IAPD{
					IAID:   ia.iaid(),
					Status: statusForPrefixError(err),
				}))
				continue
			}
			if commit {
				committed, commitErr := s.commitPrefixOfferLocked(key, clientID, lease, now)
				if commitErr != nil {
					if offer := s.offers[offerKey{LeaseKey: key, Kind: IATypePD}]; offer != nil {
						s.releaseOfferLocked(offer)
						delete(s.offers, offerKey{LeaseKey: key, Kind: IATypePD})
					}
					reply.Options.Add(mustIAPDOption(IAPD{
						IAID:   ia.iaid(),
						Status: statusForPrefixError(commitErr),
					}))
					continue
				}
				lease = committed
				delete(s.offers, offerKey{LeaseKey: key, Kind: IATypePD})
			}
			reply.Options.Add(mustIAPDOption(s.iapdForLease(lease)))
		}
	}
	return reply, nil
}

func (s *Server) handleRequestLocked(message *Message, clientID []byte, ias []clientIA, now time.Time) (*Message, error) {
	reply := s.replyFor(message, clientID, MessageReply)
	for _, ia := range ias {
		key := NewLeaseKey(clientID, ia.iaid())
		if ia.Kind == IATypeNA {
			leases := s.bindingAddressesLocked(key)
			if len(leases) == 0 {
				offer := s.offers[offerKey{LeaseKey: key, Kind: IATypeNA}]
				if offer != nil && now.Before(offer.ExpiresAt) {
					lease, err := s.commitAddressOfferLocked(key, clientID, s.leaseFromOffer(*offer, now), now)
					if err != nil {
						reply.Options.Add(mustIANAOption(IANA{IAID: ia.iaid(), Status: statusForAddressError(err)}))
						continue
					}
					delete(s.offers, offerKey{LeaseKey: key, Kind: IATypeNA})
					leases = []Lease{*lease}
				} else {
					if offer != nil {
						s.releaseOfferLocked(offer)
						delete(s.offers, offerKey{LeaseKey: key, Kind: IATypeNA})
					}
					lease, err := s.allocateAddressLeaseLocked(key, clientID, ia.IANA, now)
					if err != nil {
						reply.Options.Add(mustIANAOption(IANA{IAID: ia.iaid(), Status: statusForAddressError(err)}))
						continue
					}
					leases = []Lease{*lease}
				}
			}
			sortLeasesByAddress(leases)
			reply.Options.Add(mustIANAOption(s.ianaForLeases(ia.iaid(), leases, nil)))
		} else {
			leases := s.bindingPrefixesLocked(key)
			if len(leases) == 0 {
				offer := s.offers[offerKey{LeaseKey: key, Kind: IATypePD}]
				if offer != nil && now.Before(offer.ExpiresAt) {
					lease, err := s.commitPrefixOfferLocked(key, clientID, s.leaseFromOffer(*offer, now), now)
					if err != nil {
						reply.Options.Add(mustIAPDOption(IAPD{IAID: ia.iaid(), Status: statusForPrefixError(err)}))
						continue
					}
					delete(s.offers, offerKey{LeaseKey: key, Kind: IATypePD})
					leases = []Lease{*lease}
				} else {
					if offer != nil {
						s.releaseOfferLocked(offer)
						delete(s.offers, offerKey{LeaseKey: key, Kind: IATypePD})
					}
					lease, err := s.allocatePrefixLeaseLocked(key, clientID, ia.IAPD, now)
					if err != nil {
						reply.Options.Add(mustIAPDOption(IAPD{IAID: ia.iaid(), Status: statusForPrefixError(err)}))
						continue
					}
					leases = []Lease{*lease}
				}
			}
			sortLeasesByPrefix(leases)
			reply.Options.Add(mustIAPDOption(s.iapdForLeases(ia.iaid(), leases, nil)))
		}
	}
	return reply, nil
}

func (s *Server) handleRenewLocked(message *Message, clientID []byte, ias []clientIA, now time.Time) (*Message, error) {
	reply := s.replyFor(message, clientID, MessageReply)
	for _, ia := range ias {
		key := NewLeaseKey(clientID, ia.iaid())
		binding := s.bindings[key]
		if ia.Kind == IATypeNA {
			if binding == nil || len(binding.addresses) == 0 {
				status := Status{Code: StatusNoBinding}
				reply.Options.Add(mustIANAOption(IANA{IAID: ia.iaid(), Status: &status}))
				continue
			}
			requested := make(map[netip.Addr]struct{})
			for _, address := range ia.IANA.Addresses {
				requested[address.Address] = struct{}{}
			}
			var (
				addresses []IAAddress
				remove    []netip.Addr
			)
			for address, lease := range binding.addresses {
				delete(requested, address)
				if s.addressLeaseValid(lease) {
					lease.PreferredLifetime = s.preferredLifetime
					lease.ValidLifetime = s.validLifetime
					lease.T1 = s.t1
					lease.T2 = s.t2
					lease.UpdatedAt = now
					lease.ExpiresAt = now.Add(time.Duration(s.validLifetime) * time.Second)
					if pool := s.addressPools[lease.Pool]; pool != nil {
						_ = pool.Renew(address, leaseOwner(key, IATypeNA), lease.ExpiresAt)
					}
					addresses = append(addresses, s.iaAddress(*lease))
					continue
				}
				addresses = append(addresses, IAAddress{Address: address})
				if pool := s.addressPools[lease.Pool]; pool != nil {
					if owner, ok := pool.Owner(address); ok && owner == leaseOwner(key, IATypeNA) {
						pool.Release(address)
					}
				}
				remove = append(remove, address)
			}
			for address := range requested {
				addresses = append(addresses, IAAddress{Address: address})
			}
			for _, address := range remove {
				delete(binding.addresses, address)
			}
			binding.updatedAt = now
			if binding.empty() {
				delete(s.bindings, key)
			}
			sortIAAddresses(addresses)
			reply.Options.Add(mustIANAOption(s.ianaForAddresses(ia.iaid(), addresses, nil)))
		} else {
			if binding == nil || len(binding.prefixes) == 0 {
				status := Status{Code: StatusNoBinding}
				reply.Options.Add(mustIAPDOption(IAPD{IAID: ia.iaid(), Status: &status}))
				continue
			}
			requested := make(map[netip.Prefix]struct{})
			for _, prefix := range ia.IAPD.Prefixes {
				requested[prefix.Prefix.Masked()] = struct{}{}
			}
			var (
				prefixes []IAPrefix
				remove   []netip.Prefix
			)
			for prefix, lease := range binding.prefixes {
				delete(requested, prefix)
				if s.prefixLeaseValid(lease) {
					lease.PreferredLifetime = s.preferredLifetime
					lease.ValidLifetime = s.validLifetime
					lease.T1 = s.t1
					lease.T2 = s.t2
					lease.UpdatedAt = now
					lease.ExpiresAt = now.Add(time.Duration(s.validLifetime) * time.Second)
					if pool := s.prefixPools[lease.Pool]; pool != nil {
						_ = pool.Renew(prefix, leaseOwner(key, IATypePD), lease.ExpiresAt)
					}
					prefixes = append(prefixes, s.iaPrefix(*lease))
					continue
				}
				prefixes = append(prefixes, IAPrefix{Prefix: prefix})
				if pool := s.prefixPools[lease.Pool]; pool != nil {
					if owner, ok := pool.Owner(prefix); ok && owner == leaseOwner(key, IATypePD) {
						pool.Release(prefix)
					}
				}
				remove = append(remove, prefix)
			}
			for prefix := range requested {
				prefixes = append(prefixes, IAPrefix{Prefix: prefix})
			}
			for _, prefix := range remove {
				delete(binding.prefixes, prefix)
			}
			binding.updatedAt = now
			if binding.empty() {
				delete(s.bindings, key)
			}
			sortIAPrefixes(prefixes)
			reply.Options.Add(mustIAPDOption(s.iapdForPrefixes(ia.iaid(), prefixes, nil)))
		}
	}
	return reply, nil
}

func (s *Server) handleReleaseLocked(message *Message, clientID []byte, ias []clientIA, now time.Time) (*Message, error) {
	reply := s.replyFor(message, clientID, MessageReply)
	for _, ia := range ias {
		key := NewLeaseKey(clientID, ia.iaid())
		binding := s.bindings[key]
		if binding == nil {
			status := Status{Code: StatusNoBinding}
			if ia.Kind == IATypeNA {
				reply.Options.Add(mustIANAOption(IANA{IAID: ia.iaid(), Status: &status}))
			} else {
				reply.Options.Add(mustIAPDOption(IAPD{IAID: ia.iaid(), Status: &status}))
			}
			continue
		}
		released := 0
		if ia.Kind == IATypeNA {
			targets := make(map[netip.Addr]struct{})
			for _, address := range ia.IANA.Addresses {
				targets[address.Address] = struct{}{}
			}
			for address := range binding.addresses {
				if len(targets) > 0 {
					if _, ok := targets[address]; !ok {
						continue
					}
				}
				lease := binding.addresses[address]
				if pool := s.addressPools[lease.Pool]; pool != nil {
					pool.Release(address)
				}
				delete(binding.addresses, address)
				released++
			}
			status := Status{Code: StatusSuccess}
			if released == 0 {
				status.Code = StatusNoBinding
			}
			reply.Options.Add(mustIANAOption(IANA{IAID: ia.iaid(), Status: &status}))
		} else {
			targets := make(map[netip.Prefix]struct{})
			for _, prefix := range ia.IAPD.Prefixes {
				targets[prefix.Prefix.Masked()] = struct{}{}
			}
			for prefix := range binding.prefixes {
				if len(targets) > 0 {
					if _, ok := targets[prefix]; !ok {
						continue
					}
				}
				lease := binding.prefixes[prefix]
				if pool := s.prefixPools[lease.Pool]; pool != nil {
					pool.Release(prefix)
				}
				delete(binding.prefixes, prefix)
				released++
			}
			status := Status{Code: StatusSuccess}
			if released == 0 {
				status.Code = StatusNoBinding
			}
			reply.Options.Add(mustIAPDOption(IAPD{IAID: ia.iaid(), Status: &status}))
		}
		binding.updatedAt = now
		if binding.empty() {
			delete(s.bindings, key)
		}
	}
	return reply, nil
}

func (s *Server) handleDeclineLocked(message *Message, clientID []byte, ias []clientIA, now time.Time) (*Message, error) {
	reply := s.replyFor(message, clientID, MessageReply)
	quarantineUntil := now.Add(s.declineQuarantine)
	for _, ia := range ias {
		key := NewLeaseKey(clientID, ia.iaid())
		binding := s.bindings[key]
		if ia.Kind == IATypeNA {
			declined := 0
			notOnLink := 0
			for _, requested := range ia.IANA.Addresses {
				address := requested.Address
				if binding == nil || binding.addresses[address] == nil {
					continue
				}
				lease := binding.addresses[address]
				pool := s.addressPools[lease.Pool]
				if pool == nil || !pool.Contains(address) {
					notOnLink++
					continue
				}
				if err := pool.Decline(address, quarantineUntil); err == nil || errors.Is(err, ErrQuarantined) {
					delete(binding.addresses, address)
					declined++
				}
			}
			status := Status{Code: StatusSuccess}
			if declined == 0 {
				status.Code = StatusNoBinding
				if notOnLink > 0 {
					status.Code = StatusNotOnLink
				}
			}
			reply.Options.Add(mustIANAOption(IANA{IAID: ia.iaid(), Status: &status}))
		} else {
			declined := 0
			notOnLink := 0
			for _, requested := range ia.IAPD.Prefixes {
				prefix := requested.Prefix.Masked()
				if binding == nil || binding.prefixes[prefix] == nil {
					continue
				}
				lease := binding.prefixes[prefix]
				pool := s.prefixPools[lease.Pool]
				if pool == nil || !pool.Contains(prefix) {
					notOnLink++
					continue
				}
				if err := pool.Decline(prefix, quarantineUntil); err == nil || errors.Is(err, ErrQuarantined) {
					delete(binding.prefixes, prefix)
					declined++
				}
			}
			status := Status{Code: StatusSuccess}
			if declined == 0 {
				status.Code = StatusNoBinding
				if notOnLink > 0 {
					status.Code = StatusNotOnLink
				}
			}
			reply.Options.Add(mustIAPDOption(IAPD{IAID: ia.iaid(), Status: &status}))
		}
		if binding != nil {
			binding.updatedAt = now
			if binding.empty() {
				delete(s.bindings, key)
			}
		}
	}
	return reply, nil
}

func (s *Server) handleConfirmLocked(message *Message, clientID []byte) *Message {
	reply := s.replyFor(message, clientID, MessageReply)
	addresses := make([]netip.Addr, 0)
	for _, option := range message.Options {
		if option.Code != OptionIANA {
			continue
		}
		ia, err := DecodeIANA(option.Data)
		if err != nil {
			status := Status{Code: StatusNotOnLink, Message: "malformed IA_NA"}
			reply.Options.Add(NewStatusOption(status))
			return reply
		}
		for _, address := range ia.Addresses {
			addresses = append(addresses, address.Address)
		}
	}
	status := Status{Code: StatusSuccess}
	if len(addresses) == 0 {
		status.Code = StatusNotOnLink
	} else {
		for _, address := range addresses {
			if !s.isOnLink(address) {
				status.Code = StatusNotOnLink
				break
			}
		}
	}
	reply.Options.Add(NewStatusOption(status))
	return reply
}

func (s *Server) offerAddressLocked(key LeaseKey, duid []byte, ia *IANA, now time.Time) (*Lease, error) {
	if leases := s.bindingAddressesLocked(key); len(leases) > 0 {
		return &leases[0], nil
	}
	offer := s.offers[offerKey{LeaseKey: key, Kind: IATypeNA}]
	if offer != nil {
		if now.Before(offer.ExpiresAt) && s.offerAddressValid(offer) {
			return s.leaseFromOffer(*offer, now), nil
		}
		s.releaseOfferLocked(offer)
		delete(s.offers, offerKey{LeaseKey: key, Kind: IATypeNA})
	}
	address, pool, err := s.reserveAddressLocked(ia, offerOwner(key, IATypeNA), now.Add(s.offerLifetime))
	if err != nil {
		return nil, err
	}
	lease := &Lease{
		Key:               key,
		Kind:              IATypeNA,
		Address:           address,
		Pool:              pool.Name(),
		PreferredLifetime: s.preferredLifetime,
		ValidLifetime:     s.validLifetime,
		T1:                s.t1,
		T2:                s.t2,
		BoundAt:           now,
		UpdatedAt:         now,
		ExpiresAt:         now.Add(s.offerLifetime),
	}
	s.offers[offerKey{LeaseKey: key, Kind: IATypeNA}] = &offerState{
		Key:       key,
		Kind:      IATypeNA,
		Address:   address,
		Pool:      pool.Name(),
		ExpiresAt: now.Add(s.offerLifetime),
	}
	return lease, nil
}

func (s *Server) offerPrefixLocked(key LeaseKey, duid []byte, ia *IAPD, now time.Time) (*Lease, error) {
	if leases := s.bindingPrefixesLocked(key); len(leases) > 0 {
		return &leases[0], nil
	}
	offer := s.offers[offerKey{LeaseKey: key, Kind: IATypePD}]
	if offer != nil {
		if now.Before(offer.ExpiresAt) && s.offerPrefixValid(offer) {
			return s.leaseFromOffer(*offer, now), nil
		}
		s.releaseOfferLocked(offer)
		delete(s.offers, offerKey{LeaseKey: key, Kind: IATypePD})
	}
	prefix, pool, err := s.reservePrefixLocked(ia, offerOwner(key, IATypePD), now.Add(s.offerLifetime))
	if err != nil {
		return nil, err
	}
	lease := &Lease{
		Key:               key,
		Kind:              IATypePD,
		Prefix:            prefix,
		Pool:              pool.Name(),
		PreferredLifetime: s.preferredLifetime,
		ValidLifetime:     s.validLifetime,
		T1:                s.t1,
		T2:                s.t2,
		BoundAt:           now,
		UpdatedAt:         now,
		ExpiresAt:         now.Add(s.offerLifetime),
	}
	s.offers[offerKey{LeaseKey: key, Kind: IATypePD}] = &offerState{
		Key:       key,
		Kind:      IATypePD,
		Prefix:    prefix,
		Pool:      pool.Name(),
		ExpiresAt: now.Add(s.offerLifetime),
	}
	return lease, nil
}

func (s *Server) leaseFromOffer(offer offerState, now time.Time) *Lease {
	return &Lease{
		Key:               offer.Key,
		Kind:              offer.Kind,
		Address:           offer.Address,
		Prefix:            offer.Prefix,
		Pool:              offer.Pool,
		PreferredLifetime: s.preferredLifetime,
		ValidLifetime:     s.validLifetime,
		T1:                s.t1,
		T2:                s.t2,
		BoundAt:           now,
		UpdatedAt:         now,
		ExpiresAt:         now.Add(s.validLifetimeDurations()),
	}
}

func (s *Server) offerAddressValid(offer *offerState) bool {
	pool := s.addressPools[offer.Pool]
	if pool == nil {
		return false
	}
	owner, ok := pool.Owner(offer.Address)
	return ok && owner == offerOwner(offer.Key, IATypeNA)
}

func (s *Server) offerPrefixValid(offer *offerState) bool {
	pool := s.prefixPools[offer.Pool]
	if pool == nil {
		return false
	}
	owner, ok := pool.Owner(offer.Prefix)
	return ok && owner == offerOwner(offer.Key, IATypePD)
}

func (s *Server) commitAddressOfferLocked(key LeaseKey, duid []byte, lease *Lease, now time.Time) (*Lease, error) {
	pool := s.addressPools[lease.Pool]
	if pool == nil {
		return nil, ErrOutsidePool
	}
	expiry := now.Add(s.validLifetimeDurations())
	if err := pool.Claim(lease.Address, leaseOwner(key, IATypeNA), expiry); err != nil {
		return nil, err
	}
	committed := &Lease{
		Key:               key,
		Kind:              IATypeNA,
		Address:           lease.Address,
		Pool:              lease.Pool,
		PreferredLifetime: s.preferredLifetime,
		ValidLifetime:     s.validLifetime,
		T1:                s.t1,
		T2:                s.t2,
		BoundAt:           now,
		UpdatedAt:         now,
		ExpiresAt:         expiry,
	}
	binding := s.bindingLocked(key, duid)
	binding.addresses[committed.Address] = committed
	binding.updatedAt = now
	return committed, nil
}

func (s *Server) commitPrefixOfferLocked(key LeaseKey, duid []byte, lease *Lease, now time.Time) (*Lease, error) {
	pool := s.prefixPools[lease.Pool]
	if pool == nil {
		return nil, ErrOutsidePool
	}
	expiry := now.Add(s.validLifetimeDurations())
	if err := pool.Claim(lease.Prefix, leaseOwner(key, IATypePD), expiry); err != nil {
		return nil, err
	}
	committed := &Lease{
		Key:               key,
		Kind:              IATypePD,
		Prefix:            lease.Prefix,
		Pool:              lease.Pool,
		PreferredLifetime: s.preferredLifetime,
		ValidLifetime:     s.validLifetime,
		T1:                s.t1,
		T2:                s.t2,
		BoundAt:           now,
		UpdatedAt:         now,
		ExpiresAt:         expiry,
	}
	binding := s.bindingLocked(key, duid)
	binding.prefixes[committed.Prefix] = committed
	binding.updatedAt = now
	return committed, nil
}

func (s *Server) allocateAddressLeaseLocked(key LeaseKey, duid []byte, ia *IANA, now time.Time) (*Lease, error) {
	address, pool, err := s.reserveAddressLocked(ia, leaseOwner(key, IATypeNA), now.Add(s.validLifetimeDurations()))
	if err != nil {
		return nil, err
	}
	lease := &Lease{
		Key:               key,
		Kind:              IATypeNA,
		Address:           address,
		Pool:              pool.Name(),
		PreferredLifetime: s.preferredLifetime,
		ValidLifetime:     s.validLifetime,
		T1:                s.t1,
		T2:                s.t2,
		BoundAt:           now,
		UpdatedAt:         now,
		ExpiresAt:         now.Add(s.validLifetimeDurations()),
	}
	binding := s.bindingLocked(key, duid)
	binding.addresses[address] = lease
	binding.updatedAt = now
	return lease, nil
}

func (s *Server) allocatePrefixLeaseLocked(key LeaseKey, duid []byte, ia *IAPD, now time.Time) (*Lease, error) {
	prefix, pool, err := s.reservePrefixLocked(ia, leaseOwner(key, IATypePD), now.Add(s.validLifetimeDurations()))
	if err != nil {
		return nil, err
	}
	lease := &Lease{
		Key:               key,
		Kind:              IATypePD,
		Prefix:            prefix,
		Pool:              pool.Name(),
		PreferredLifetime: s.preferredLifetime,
		ValidLifetime:     s.validLifetime,
		T1:                s.t1,
		T2:                s.t2,
		BoundAt:           now,
		UpdatedAt:         now,
		ExpiresAt:         now.Add(s.validLifetimeDurations()),
	}
	binding := s.bindingLocked(key, duid)
	binding.prefixes[prefix] = lease
	binding.updatedAt = now
	return lease, nil
}

func (s *Server) reserveAddressLocked(ia *IANA, owner string, expiresAt time.Time) (netip.Addr, *AddressPool, error) {
	for _, hint := range ia.Addresses {
		address := hint.Address
		if !address.IsValid() || !address.Is6() || address.Is4In6() {
			continue
		}
		for _, name := range s.addressOrder {
			pool := s.addressPools[name]
			if pool == nil || !pool.Contains(address) {
				continue
			}
			if err := pool.AllocateExact(address, owner, expiresAt); err == nil {
				return address, pool, nil
			}
		}
	}
	for _, name := range s.addressOrder {
		pool := s.addressPools[name]
		if pool == nil {
			continue
		}
		if address, err := pool.AllocateUntil(owner, expiresAt); err == nil {
			return address, pool, nil
		}
	}
	return netip.Addr{}, nil, ErrPoolExhausted
}

func (s *Server) reservePrefixLocked(ia *IAPD, owner string, expiresAt time.Time) (netip.Prefix, *PrefixPool, error) {
	for _, hint := range ia.Prefixes {
		prefix := hint.Prefix.Masked()
		for _, name := range s.prefixOrder {
			pool := s.prefixPools[name]
			if pool == nil || !pool.Contains(prefix) {
				continue
			}
			if err := pool.AllocateExact(prefix, owner, expiresAt); err == nil {
				return prefix, pool, nil
			}
		}
	}
	desired := 0
	for _, hint := range ia.Prefixes {
		if hint.Prefix.IsValid() {
			desired = hint.Prefix.Bits()
			break
		}
	}
	if desired == 0 {
		desired = s.defaultPrefixLength
	}
	for _, name := range s.prefixOrder {
		pool := s.prefixPools[name]
		if pool == nil {
			continue
		}
		length := desired
		if length < pool.Parent().Bits() {
			length = pool.Parent().Bits()
		}
		if length > 128 {
			continue
		}
		if prefix, err := pool.AllocateUntil(length, owner, expiresAt); err == nil {
			return prefix, pool, nil
		}
	}
	return netip.Prefix{}, nil, ErrPoolExhausted
}

func (s *Server) bindingAddressesLocked(key LeaseKey) []Lease {
	binding := s.bindings[key]
	if binding == nil {
		return nil
	}
	leases := make([]Lease, 0, len(binding.addresses))
	for _, lease := range binding.addresses {
		leases = append(leases, *lease)
	}
	sortLeasesByAddress(leases)
	return leases
}

func (s *Server) bindingPrefixesLocked(key LeaseKey) []Lease {
	binding := s.bindings[key]
	if binding == nil {
		return nil
	}
	leases := make([]Lease, 0, len(binding.prefixes))
	for _, lease := range binding.prefixes {
		leases = append(leases, *lease)
	}
	sortLeasesByPrefix(leases)
	return leases
}

func (s *Server) ianaForLease(lease *Lease) IANA {
	return s.ianaForLeases(lease.Key.IAID, []Lease{*lease}, nil)
}

func (s *Server) iapdForLease(lease *Lease) IAPD {
	return s.iapdForLeases(lease.Key.IAID, []Lease{*lease}, nil)
}

func (s *Server) ianaForLeases(iaid uint32, leases []Lease, status *Status) IANA {
	addresses := make([]IAAddress, 0, len(leases))
	for _, lease := range leases {
		addresses = append(addresses, s.iaAddress(lease))
	}
	return s.ianaForAddresses(iaid, addresses, status)
}

func (s *Server) iapdForLeases(iaid uint32, leases []Lease, status *Status) IAPD {
	prefixes := make([]IAPrefix, 0, len(leases))
	for _, lease := range leases {
		prefixes = append(prefixes, s.iaPrefix(lease))
	}
	return s.iapdForPrefixes(iaid, prefixes, status)
}

func (s *Server) ianaForAddresses(iaid uint32, addresses []IAAddress, status *Status) IANA {
	ia := IANA{IAID: iaid, Addresses: addresses, Status: status}
	if allAddressesActive(addresses) {
		ia.T1 = s.t1
		ia.T2 = s.t2
	}
	return ia
}

func (s *Server) iapdForPrefixes(iaid uint32, prefixes []IAPrefix, status *Status) IAPD {
	ia := IAPD{IAID: iaid, Prefixes: prefixes, Status: status}
	if allPrefixesActive(prefixes) {
		ia.T1 = s.t1
		ia.T2 = s.t2
	}
	return ia
}

func allAddressesActive(addresses []IAAddress) bool {
	if len(addresses) == 0 {
		return false
	}
	for _, address := range addresses {
		if address.PreferredLifetime == 0 || address.ValidLifetime == 0 {
			return false
		}
	}
	return true
}

func allPrefixesActive(prefixes []IAPrefix) bool {
	if len(prefixes) == 0 {
		return false
	}
	for _, prefix := range prefixes {
		if prefix.PreferredLifetime == 0 || prefix.ValidLifetime == 0 {
			return false
		}
	}
	return true
}

func (s *Server) iaAddress(lease Lease) IAAddress {
	return IAAddress{
		Address:           lease.Address,
		PreferredLifetime: lease.PreferredLifetime,
		ValidLifetime:     lease.ValidLifetime,
	}
}

func (s *Server) iaPrefix(lease Lease) IAPrefix {
	return IAPrefix{
		Prefix:            lease.Prefix,
		PreferredLifetime: lease.PreferredLifetime,
		ValidLifetime:     lease.ValidLifetime,
	}
}

func (s *Server) validLifetimeDurations() time.Duration {
	return time.Duration(s.validLifetime) * time.Second
}

func statusForAddressError(err error) *Status {
	switch {
	case errors.Is(err, ErrPoolExhausted):
		return &Status{Code: StatusNoAddrsAvail, Message: "no addresses available"}
	default:
		return &Status{Code: StatusUnspecFail, Message: err.Error()}
	}
}

func statusForPrefixError(err error) *Status {
	switch {
	case errors.Is(err, ErrPoolExhausted):
		return &Status{Code: StatusNoPrefixAvail, Message: "no prefixes available"}
	default:
		return &Status{Code: StatusUnspecFail, Message: err.Error()}
	}
}

func mustIANAOption(ia IANA) Option {
	option, err := EncodeIANA(ia)
	if err != nil {
		panic(err)
	}
	return option
}

func mustIAPDOption(ia IAPD) Option {
	option, err := EncodeIAPD(ia)
	if err != nil {
		panic(err)
	}
	return option
}

func sortLeasesByAddress(leases []Lease) {
	sort.Slice(leases, func(i, j int) bool {
		return leases[i].Address.Compare(leases[j].Address) < 0
	})
}

func sortLeasesByPrefix(leases []Lease) {
	sort.Slice(leases, func(i, j int) bool {
		if leases[i].Prefix.Addr() == leases[j].Prefix.Addr() {
			return leases[i].Prefix.Bits() < leases[j].Prefix.Bits()
		}
		return leases[i].Prefix.Addr().Compare(leases[j].Prefix.Addr()) < 0
	})
}

func sortIAAddresses(addresses []IAAddress) {
	sort.Slice(addresses, func(i, j int) bool {
		return addresses[i].Address.Compare(addresses[j].Address) < 0
	})
}

func sortIAPrefixes(prefixes []IAPrefix) {
	sort.Slice(prefixes, func(i, j int) bool {
		if prefixes[i].Prefix.Addr() == prefixes[j].Prefix.Addr() {
			return prefixes[i].Prefix.Bits() < prefixes[j].Prefix.Bits()
		}
		return prefixes[i].Prefix.Addr().Compare(prefixes[j].Prefix.Addr()) < 0
	})
}
