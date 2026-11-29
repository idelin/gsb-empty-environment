package dhcpv6

import (
	"bytes"
	"fmt"
	"net/netip"
	"sort"
	"sync"
	"time"
)

const (
	DefaultPreferredLifetime uint32 = 3600
	DefaultValidLifetime     uint32 = 7200
	DefaultT1                uint32 = 1800
	DefaultT2                uint32 = 2700
	DefaultDeclineQuarantine        = 5 * time.Minute
	DefaultOfferLifetime            = time.Minute
	DefaultPrefixLength             = 64
)

type AddressPoolConfig struct {
	Name     string
	Prefix   netip.Prefix
	Reserved []netip.Addr
	Exclude  []netip.Prefix
}

type PrefixPoolConfig struct {
	Name     string
	Prefix   netip.Prefix
	Reserved []netip.Prefix
}

type ServerConfig struct {
	ServerDUID          []byte
	RapidCommit         bool
	PreferredLifetime   uint32
	ValidLifetime       uint32
	T1                  uint32
	T2                  uint32
	DeclineQuarantine   time.Duration
	OfferLifetime       time.Duration
	DefaultPrefixLength int
	AddressPools        []AddressPoolConfig
	PrefixPools         []PrefixPoolConfig
	LinkPrefixes        []netip.Prefix
	Clock               func() time.Time
}

type Config = ServerConfig

type Server struct {
	mu                  sync.Mutex
	serverDUID          []byte
	rapidCommit         bool
	preferredLifetime   uint32
	validLifetime       uint32
	t1                  uint32
	t2                  uint32
	declineQuarantine   time.Duration
	offerLifetime       time.Duration
	defaultPrefixLength int
	addressPools        map[string]*AddressPool
	addressOrder        []string
	prefixPools         map[string]*PrefixPool
	prefixOrder         []string
	linkPrefixes        []netip.Prefix
	now                 func() time.Time
	bindings            map[LeaseKey]*bindingState
	offers              map[offerKey]*offerState
}

type bindingState struct {
	key       LeaseKey
	duid      []byte
	addresses map[netip.Addr]*Lease
	prefixes  map[netip.Prefix]*Lease
	updatedAt time.Time
}

type offerKey struct {
	LeaseKey
	Kind IAType
}

type offerState struct {
	Key       LeaseKey
	Kind      IAType
	Address   netip.Addr
	Prefix    netip.Prefix
	Pool      string
	ExpiresAt time.Time
}

func NewServer(config ServerConfig) (*Server, error) {
	if len(config.ServerDUID) == 0 {
		return nil, fmt.Errorf("%w: ServerDUID is required", ErrInvalidMessage)
	}
	if config.PreferredLifetime == 0 && config.ValidLifetime == 0 {
		config.PreferredLifetime = DefaultPreferredLifetime
		config.ValidLifetime = DefaultValidLifetime
	}
	if config.ValidLifetime == 0 {
		return nil, fmt.Errorf("%w: ValidLifetime must be positive", ErrInvalidLifetimes)
	}
	if config.T1 == 0 && config.T2 == 0 {
		config.T1 = config.PreferredLifetime / 2
		config.T2 = (config.PreferredLifetime * 3) / 4
		if config.T2 <= config.T1 {
			config.T1 = 1
			config.T2 = config.PreferredLifetime
		}
	}
	if err := ValidateLifetimes(config.PreferredLifetime, config.ValidLifetime, config.T1, config.T2); err != nil {
		return nil, err
	}
	if config.DeclineQuarantine == 0 {
		config.DeclineQuarantine = DefaultDeclineQuarantine
	}
	if config.DeclineQuarantine < 0 {
		return nil, fmt.Errorf("%w: DeclineQuarantine must not be negative", ErrInvalidPool)
	}
	if config.OfferLifetime == 0 {
		config.OfferLifetime = DefaultOfferLifetime
	}
	if config.OfferLifetime < 0 {
		return nil, fmt.Errorf("%w: OfferLifetime must not be negative", ErrInvalidPool)
	}
	if config.DefaultPrefixLength == 0 {
		config.DefaultPrefixLength = DefaultPrefixLength
	}
	if config.DefaultPrefixLength < 1 || config.DefaultPrefixLength > 128 {
		return nil, fmt.Errorf("%w: default prefix length %d", ErrInvalidPrefixLength, config.DefaultPrefixLength)
	}
	now := config.Clock
	if now == nil {
		now = time.Now
	}
	server := &Server{
		serverDUID:          append([]byte(nil), config.ServerDUID...),
		rapidCommit:         config.RapidCommit,
		preferredLifetime:   config.PreferredLifetime,
		validLifetime:       config.ValidLifetime,
		t1:                  config.T1,
		t2:                  config.T2,
		declineQuarantine:   config.DeclineQuarantine,
		offerLifetime:       config.OfferLifetime,
		defaultPrefixLength: config.DefaultPrefixLength,
		addressPools:        make(map[string]*AddressPool),
		prefixPools:         make(map[string]*PrefixPool),
		now:                 now,
		bindings:            make(map[LeaseKey]*bindingState),
		offers:              make(map[offerKey]*offerState),
	}
	for index, poolConfig := range config.AddressPools {
		name := poolConfig.Name
		if name == "" {
			name = fmt.Sprintf("addr-%d", index)
		}
		if _, exists := server.addressPools[name]; exists {
			return nil, fmt.Errorf("%w: duplicate address pool %q", ErrInvalidPool, name)
		}
		pool, err := NewAddressPool(name, poolConfig.Prefix)
		if err != nil {
			return nil, err
		}
		for _, address := range poolConfig.Reserved {
			if err := pool.Reserve(address); err != nil {
				return nil, err
			}
		}
		for _, prefix := range poolConfig.Exclude {
			if err := pool.Exclude(prefix); err != nil {
				return nil, err
			}
		}
		server.addressPools[name] = pool
		server.addressOrder = append(server.addressOrder, name)
	}
	for index, poolConfig := range config.PrefixPools {
		name := poolConfig.Name
		if name == "" {
			name = fmt.Sprintf("pd-%d", index)
		}
		if _, exists := server.prefixPools[name]; exists {
			return nil, fmt.Errorf("%w: duplicate prefix pool %q", ErrInvalidPool, name)
		}
		pool, err := NewPrefixPool(name, poolConfig.Prefix)
		if err != nil {
			return nil, err
		}
		for _, prefix := range poolConfig.Reserved {
			if err := pool.Reserve(prefix); err != nil {
				return nil, err
			}
		}
		server.prefixPools[name] = pool
		server.prefixOrder = append(server.prefixOrder, name)
	}
	for _, prefix := range config.LinkPrefixes {
		normalized, err := normalizePoolPrefix(prefix)
		if err != nil {
			return nil, err
		}
		server.linkPrefixes = append(server.linkPrefixes, normalized)
	}
	return server, nil
}

func (s *Server) ServerDUID() []byte {
	if s == nil {
		return nil
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]byte(nil), s.serverDUID...)
}

func (s *Server) RapidCommitEnabled() bool {
	if s == nil {
		return false
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.rapidCommit
}

func (s *Server) AddressPool(name string) *AddressPool {
	if s == nil {
		return nil
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.addressPools[name]
}

func (s *Server) PrefixPool(name string) *PrefixPool {
	if s == nil {
		return nil
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.prefixPools[name]
}

func (s *Server) AddAddressPool(pool *AddressPool) error {
	if s == nil || pool == nil {
		return ErrInvalidPool
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if _, exists := s.addressPools[pool.Name()]; exists {
		return fmt.Errorf("%w: duplicate address pool %q", ErrInvalidPool, pool.Name())
	}
	s.addressPools[pool.Name()] = pool
	s.addressOrder = append(s.addressOrder, pool.Name())
	return nil
}

func (s *Server) AddPrefixPool(pool *PrefixPool) error {
	if s == nil || pool == nil {
		return ErrInvalidPool
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if _, exists := s.prefixPools[pool.Name()]; exists {
		return fmt.Errorf("%w: duplicate prefix pool %q", ErrInvalidPool, pool.Name())
	}
	s.prefixPools[pool.Name()] = pool
	s.prefixOrder = append(s.prefixOrder, pool.Name())
	return nil
}

func (s *Server) RemoveAddressPool(name string) bool {
	if s == nil {
		return false
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if _, exists := s.addressPools[name]; !exists {
		return false
	}
	delete(s.addressPools, name)
	for index, poolName := range s.addressOrder {
		if poolName == name {
			s.addressOrder = append(s.addressOrder[:index], s.addressOrder[index+1:]...)
			break
		}
	}
	return true
}

func (s *Server) RemovePrefixPool(name string) bool {
	if s == nil {
		return false
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if _, exists := s.prefixPools[name]; !exists {
		return false
	}
	delete(s.prefixPools, name)
	for index, poolName := range s.prefixOrder {
		if poolName == name {
			s.prefixOrder = append(s.prefixOrder[:index], s.prefixOrder[index+1:]...)
			break
		}
	}
	return true
}

func (s *Server) SetLinkPrefixes(prefixes []netip.Prefix) error {
	if s == nil {
		return ErrInvalidPool
	}
	normalized := make([]netip.Prefix, 0, len(prefixes))
	for _, prefix := range prefixes {
		value, err := normalizePoolPrefix(prefix)
		if err != nil {
			return err
		}
		normalized = append(normalized, value)
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.linkPrefixes = normalized
	return nil
}

func (s *Server) LinkPrefixes() []netip.Prefix {
	if s == nil {
		return nil
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]netip.Prefix(nil), s.linkPrefixes...)
}

func (s *Server) Binding(duid []byte, iaid uint32) (Binding, bool) {
	return s.BindingByKey(NewLeaseKey(duid, iaid))
}

func (s *Server) BindingByKey(key LeaseKey) (Binding, bool) {
	if s == nil {
		return Binding{}, false
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	binding := s.bindings[key]
	if binding == nil {
		return Binding{}, false
	}
	return binding.view(), true
}

func (s *Server) Bindings() []Binding {
	if s == nil {
		return nil
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	bindings := make([]Binding, 0, len(s.bindings))
	for _, binding := range s.bindings {
		bindings = append(bindings, binding.view())
	}
	sort.Slice(bindings, func(i, j int) bool {
		if bindings[i].Key.DUID != bindings[j].Key.DUID {
			return bindings[i].Key.DUID < bindings[j].Key.DUID
		}
		return bindings[i].Key.IAID < bindings[j].Key.IAID
	})
	return bindings
}

func (s *Server) Cleanup() {
	if s == nil {
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.cleanupLocked(s.now())
}

func (s *Server) bindingLocked(key LeaseKey, duid []byte) *bindingState {
	binding := s.bindings[key]
	if binding == nil {
		binding = &bindingState{
			key:       key,
			duid:      append([]byte(nil), duid...),
			addresses: make(map[netip.Addr]*Lease),
			prefixes:  make(map[netip.Prefix]*Lease),
		}
		s.bindings[key] = binding
	}
	return binding
}

func (b *bindingState) view() Binding {
	binding := Binding{
		Key:       b.key,
		UpdatedAt: b.updatedAt,
	}
	for _, lease := range b.addresses {
		binding.Addresses = append(binding.Addresses, *lease)
	}
	for _, lease := range b.prefixes {
		binding.Prefixes = append(binding.Prefixes, *lease)
	}
	sort.Slice(binding.Addresses, func(i, j int) bool {
		return binding.Addresses[i].Address.Compare(binding.Addresses[j].Address) < 0
	})
	sort.Slice(binding.Prefixes, func(i, j int) bool {
		if binding.Prefixes[i].Prefix.Addr() == binding.Prefixes[j].Prefix.Addr() {
			return binding.Prefixes[i].Prefix.Bits() < binding.Prefixes[j].Prefix.Bits()
		}
		return binding.Prefixes[i].Prefix.Addr().Compare(binding.Prefixes[j].Prefix.Addr()) < 0
	})
	return binding
}

func (b *bindingState) empty() bool {
	return len(b.addresses) == 0 && len(b.prefixes) == 0
}

func (s *Server) cleanupLocked(now time.Time) {
	for _, pool := range s.addressPools {
		pool.ReclaimExpired(now)
	}
	for _, pool := range s.prefixPools {
		pool.ReclaimExpired(now)
	}
	for key, offer := range s.offers {
		if now.Before(offer.ExpiresAt) {
			continue
		}
		s.releaseOfferLocked(offer)
		delete(s.offers, key)
	}
	for key, binding := range s.bindings {
		for address, lease := range binding.addresses {
			if lease.Expired(now) {
				delete(binding.addresses, address)
			}
		}
		for prefix, lease := range binding.prefixes {
			if lease.Expired(now) {
				delete(binding.prefixes, prefix)
			}
		}
		if binding.empty() {
			delete(s.bindings, key)
		}
	}
}

func (s *Server) releaseOfferLocked(offer *offerState) {
	owner := offerOwner(offer.Key, offer.Kind)
	switch offer.Kind {
	case IATypeNA:
		if pool := s.addressPools[offer.Pool]; pool != nil {
			pool.ReleaseOwner(owner)
		}
	case IATypePD:
		if pool := s.prefixPools[offer.Pool]; pool != nil {
			pool.ReleaseOwner(owner)
		}
	}
}

func (s *Server) isOnLink(address netip.Addr) bool {
	if len(s.linkPrefixes) > 0 {
		for _, prefix := range s.linkPrefixes {
			if prefix.Contains(address) {
				return true
			}
		}
		return false
	}
	for _, name := range s.addressOrder {
		if pool := s.addressPools[name]; pool != nil && pool.Contains(address) {
			return true
		}
	}
	return false
}

func (s *Server) addressLeaseValid(lease *Lease) bool {
	pool := s.addressPools[lease.Pool]
	if pool == nil || !pool.Contains(lease.Address) || !s.isOnLink(lease.Address) {
		return false
	}
	owner, ok := pool.Owner(lease.Address)
	return ok && owner == leaseOwner(lease.Key, IATypeNA)
}

func (s *Server) prefixLeaseValid(lease *Lease) bool {
	pool := s.prefixPools[lease.Pool]
	if pool == nil || !pool.Contains(lease.Prefix) {
		return false
	}
	owner, ok := pool.Owner(lease.Prefix)
	return ok && owner == leaseOwner(lease.Key, IATypePD)
}

func leaseOwner(key LeaseKey, kind IAType) string {
	return fmt.Sprintf("lease/%s/%x/%d", kind, []byte(key.DUID), key.IAID)
}

func offerOwner(key LeaseKey, kind IAType) string {
	return fmt.Sprintf("offer/%s/%x/%d", kind, []byte(key.DUID), key.IAID)
}

func sameDUID(left, right []byte) bool {
	return bytes.Equal(left, right)
}
