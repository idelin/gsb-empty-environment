package mip6rrp

import (
	"fmt"
	"io"
	"net/netip"
	"sync"
	"time"
)

// Config configures a CorrespondentNode.
//
// Key is Kcn and must be non-empty. Turning on SHA-256 requires the peer to
// negotiate the same extension; the zero value HashSHA1 is the RFC 6275
// interoperable default.
type Config struct {
	Key                []byte
	HashAlgorithm      HashAlgorithm
	NonceLifetime      time.Duration
	NonceRotation      time.Duration
	NonceHistory       int
	MaxBindingLifetime uint32
	Random             io.Reader
	Now                func() time.Time
}

// CorrespondentNode is a stateful Mobile IPv6 correspondent node. It issues
// Home/Care-of Tests and authenticates correspondent Binding Updates.
type CorrespondentNode struct {
	mu       sync.Mutex
	key      []byte
	alg      HashAlgorithm
	nonces   *nonceTable
	tests    map[testRecordKey]testRecord
	bindings map[netip.Addr]*Binding
	maxLife  uint32
	now      func() time.Time
}

// CN is a short alias for CorrespondentNode.
type CN = CorrespondentNode

type testPath uint8

const (
	testPathHome testPath = iota
	testPathCareOf
)

type testRecordKey struct {
	path       testPath
	address    netip.Addr
	nonceIndex uint16
}

type testRecord struct {
	path     testPath
	address  netip.Addr
	cookie   uint64
	issuedAt time.Time
	expires  time.Time
}

// Binding is the CN's cached association between a mobile node's home address
// and care-of address. Sequence history is retained after deletion or expiry to
// reject later replays and rollbacks for the same home address.
type Binding struct {
	HomeAddress      netip.Addr
	CareOfAddress    netip.Addr
	Sequence         uint16
	Lifetime         uint32
	Expires          time.Time
	Infinite         bool
	Deleted          bool
	HomeNonceIndex   uint16
	CareOfNonceIndex uint16
}

// ActiveAt reports whether the binding currently forwards traffic.
func (b Binding) ActiveAt(t time.Time) bool {
	if b.Deleted {
		return false
	}
	if b.Infinite {
		return true
	}
	return t.Before(b.Expires)
}

// BindingResult is returned after a successfully authenticated Binding Update.
type BindingResult struct {
	Binding              Binding
	Acknowledgement      *BindingAcknowledgement
	AcknowledgementBytes []byte
}

// NewCN creates a correspondent node.
func NewCN(config Config) (*CorrespondentNode, error) {
	return NewCorrespondentNode(config)
}

// NewCorrespondentNode creates a correspondent node.
func NewCorrespondentNode(config Config) (*CorrespondentNode, error) {
	if len(config.Key) == 0 {
		return nil, ErrInvalidKey
	}
	if config.HashAlgorithm != HashSHA1 && config.HashAlgorithm != HashSHA256 {
		return nil, fmt.Errorf("%w: %d", ErrUnsupportedHashAlgorithm, config.HashAlgorithm)
	}
	now := config.Now
	if now == nil {
		now = time.Now
	}
	if config.MaxBindingLifetime > 65535 {
		return nil, fmt.Errorf("mip6: MaxBindingLifetime %d exceeds 16-bit lifetime", config.MaxBindingLifetime)
	}

	nonces, err := newNonceTable(
		config.Random,
		now,
		config.NonceLifetime,
		config.NonceRotation,
		config.NonceHistory,
	)
	if err != nil {
		return nil, err
	}

	return &CorrespondentNode{
		key:      append([]byte(nil), config.Key...),
		alg:      config.HashAlgorithm,
		nonces:   nonces,
		tests:    make(map[testRecordKey]testRecord),
		bindings: make(map[netip.Addr]*Binding),
		maxLife:  config.MaxBindingLifetime,
		now:      now,
	}, nil
}

// CurrentNonceIndex returns the nonce index currently used to mint tokens. It
// rolls the nonce first if the configured rotation interval has elapsed.
func (cn *CorrespondentNode) CurrentNonceIndex() uint16 {
	cn.mu.Lock()
	defer cn.mu.Unlock()
	index, _, err := cn.nonces.currentNonce()
	if err != nil {
		return cn.nonces.current
	}
	return index
}

// RotateNonce retires the current nonce for new token issuance but keeps it in
// the rolling table for the configured history and lifetime, enabling a clean
// handover for in-flight tests.
func (cn *CorrespondentNode) RotateNonce() uint16 {
	cn.mu.Lock()
	defer cn.mu.Unlock()
	index, err := cn.nonces.rotate()
	if err != nil {
		return cn.nonces.current
	}
	return index
}

// ExpireNonces removes expired nonce entries immediately. Any subsequent
// Binding Update that refers to a removed index is rejected as stale.
func (cn *CorrespondentNode) ExpireNonces() int {
	cn.mu.Lock()
	defer cn.mu.Unlock()
	now := cn.now()
	removed := cn.nonces.purge(now)
	for key, record := range cn.tests {
		if !now.Before(record.expires) {
			delete(cn.tests, key)
		}
	}
	return removed
}

// NonceInfo returns lifecycle information for an index still in the rolling
// table.
func (cn *CorrespondentNode) NonceInfo(index uint16) (NonceInfo, bool) {
	cn.mu.Lock()
	defer cn.mu.Unlock()
	return cn.nonces.info(index)
}

// Binding returns a copy of the CN's binding state, including retained
// sequence history for deleted bindings.
func (cn *CorrespondentNode) Binding(home netip.Addr) (Binding, bool) {
	cn.mu.Lock()
	defer cn.mu.Unlock()
	home = home.WithZone("")
	b, ok := cn.bindings[home]
	if !ok {
		return Binding{}, false
	}
	return *b, true
}

// HandleHomeTestInit processes a HoTI received from the claimed home address.
// It returns a HoT that echoes the Home Init Cookie and carries a home keygen
// token derived from the current CN nonce.
func (cn *CorrespondentNode) HandleHomeTestInit(
	homeAddr netip.Addr,
	msg *HomeTestInit,
) (*HomeTest, error) {
	homeAddr, err := normalizeUnicastIPv6(homeAddr)
	if err != nil {
		return nil, err
	}
	if msg == nil {
		return nil, fmt.Errorf("%w: nil Home Test Init", ErrMalformedMobilityHeader)
	}

	cn.mu.Lock()
	defer cn.mu.Unlock()
	cn.purgeExpiredTests(cn.now())

	index, nonce, err := cn.nonces.currentNonce()
	if err != nil {
		return nil, err
	}
	token, err := DeriveHomeKeygenToken(cn.alg, cn.key, homeAddr, nonce)
	if err != nil {
		return nil, err
	}
	if info, ok := cn.nonces.info(index); ok {
		cn.tests[testRecordKey{path: testPathHome, address: homeAddr, nonceIndex: index}] = testRecord{
			path:     testPathHome,
			address:  homeAddr,
			cookie:   msg.HomeInitCookie,
			issuedAt: info.Created,
			expires:  info.Expires,
		}
	}

	return &HomeTest{
		HomeNonceIndex:  index,
		HomeInitCookie:  msg.HomeInitCookie,
		HomeKeygenToken: token,
	}, nil
}

// HandleCareOfTestInit processes a CoTI received from the claimed care-of
// address. The source address of the CoTI is the address that will be
// authorized by the care-of token.
func (cn *CorrespondentNode) HandleCareOfTestInit(
	careOfAddr netip.Addr,
	msg *CareOfTestInit,
) (*CareOfTest, error) {
	careOfAddr, err := normalizeUnicastIPv6(careOfAddr)
	if err != nil {
		return nil, err
	}
	if msg == nil {
		return nil, fmt.Errorf("%w: nil Care-of Test Init", ErrMalformedMobilityHeader)
	}

	cn.mu.Lock()
	defer cn.mu.Unlock()
	cn.purgeExpiredTests(cn.now())

	index, nonce, err := cn.nonces.currentNonce()
	if err != nil {
		return nil, err
	}
	token, err := DeriveCareOfKeygenToken(cn.alg, cn.key, careOfAddr, nonce)
	if err != nil {
		return nil, err
	}
	if info, ok := cn.nonces.info(index); ok {
		cn.tests[testRecordKey{path: testPathCareOf, address: careOfAddr, nonceIndex: index}] = testRecord{
			path:     testPathCareOf,
			address:  careOfAddr,
			cookie:   msg.CareOfInitCookie,
			issuedAt: info.Created,
			expires:  info.Expires,
		}
	}

	return &CareOfTest{
		CareOfNonceIndex:  index,
		CareOfInitCookie:  msg.CareOfInitCookie,
		CareOfKeygenToken: token,
	}, nil
}

// HandleBindingUpdate authenticates and processes a complete Binding Update
// Mobility Header.
//
// sourceCareOfAddr and correspondentAddr are the IPv6 source and destination
// addresses of the packet carrying rawBU. homeAddr is the mobile node's home
// address, normally obtained from the Home Address destination option. The
// Alternate Care-of Address option, when present, overrides sourceCareOfAddr
// for both token derivation and MAC verification.
func (cn *CorrespondentNode) HandleBindingUpdate(
	sourceCareOfAddr netip.Addr,
	correspondentAddr netip.Addr,
	homeAddr netip.Addr,
	rawBU []byte,
) (*BindingResult, error) {
	sourceCareOfAddr, err := normalizeUnicastIPv6(sourceCareOfAddr)
	if err != nil {
		return nil, err
	}
	correspondentAddr, err = normalizeUnicastIPv6(correspondentAddr)
	if err != nil {
		return nil, err
	}
	homeAddr, err = normalizeUnicastIPv6(homeAddr)
	if err != nil {
		return nil, err
	}

	bu, err := ParseBindingUpdate(rawBU)
	if err != nil {
		return nil, err
	}
	if bu.Flags&BindingUpdateFlagHomeRegistration != 0 {
		return nil, ErrHomeRegistrationAtCN
	}

	homeIndex, careOfIndex, err := bu.NonceIndices()
	if err != nil {
		return nil, err
	}
	careOfAddr := sourceCareOfAddr
	if alt, found, err := bu.AlternateCareOfAddress(); err != nil {
		return nil, err
	} else if found {
		careOfAddr, err = normalizeUnicastIPv6(alt)
		if err != nil {
			return nil, err
		}
	}

	if _, _, err := bu.Authenticator(); err != nil {
		return nil, err
	}

	cn.mu.Lock()
	defer cn.mu.Unlock()
	cn.purgeExpiredTests(cn.now())

	homeNonce, err := cn.nonces.lookup(homeIndex)
	if err != nil {
		return nil, fmt.Errorf("%w: home nonce %d", err, homeIndex)
	}
	careOfNonce, err := cn.nonces.lookup(careOfIndex)
	if err != nil {
		return nil, fmt.Errorf("%w: care-of nonce %d", err, careOfIndex)
	}
	if !cn.hasTestRecord(testPathHome, homeAddr, homeIndex) {
		return nil, fmt.Errorf("%w: home address", ErrTestNotCompleted)
	}
	if !cn.hasTestRecord(testPathCareOf, careOfAddr, careOfIndex) {
		return nil, fmt.Errorf("%w: care-of address", ErrTestNotCompleted)
	}

	homeToken, err := DeriveHomeKeygenToken(cn.alg, cn.key, homeAddr, homeNonce)
	if err != nil {
		return nil, err
	}
	careOfToken, err := DeriveCareOfKeygenToken(cn.alg, cn.key, careOfAddr, careOfNonce)
	if err != nil {
		return nil, err
	}
	kbm, err := BindingManagementKeyWithAlgorithm(cn.alg, homeToken, careOfToken)
	if err != nil {
		return nil, err
	}
	if err := AuthenticateBindingUpdate(bu, rawBU, careOfAddr, correspondentAddr, kbm, cn.alg); err != nil {
		return nil, err
	}

	now := cn.now()
	if previous, ok := cn.bindings[homeAddr]; ok {
		if bu.Sequence == previous.Sequence {
			return nil, ErrSequenceReplay
		}
		if !sequenceGreaterThan(bu.Sequence, previous.Sequence) {
			return nil, ErrSequenceRollback
		}
	}

	lifetime := bu.Lifetime
	if cn.maxLife != 0 && (lifetime == 65535 || lifetime > cn.maxLife) {
		lifetime = cn.maxLife
	}
	binding := &Binding{
		HomeAddress:      homeAddr,
		CareOfAddress:    careOfAddr,
		Sequence:         bu.Sequence,
		Lifetime:         lifetime,
		HomeNonceIndex:   homeIndex,
		CareOfNonceIndex: careOfIndex,
	}
	switch lifetime {
	case 0:
		binding.Deleted = true
		binding.Expires = now
	case 65535:
		binding.Infinite = true
	default:
		binding.Expires = now.Add(time.Duration(lifetime) * time.Second)
	}
	cn.bindings[homeAddr] = binding

	result := &BindingResult{Binding: *binding}
	if bu.Flags&BindingUpdateFlagAcknowledge != 0 {
		ack := &BindingAcknowledgement{
			Status:   BindingStatusSuccess,
			Sequence: bu.Sequence,
			Lifetime: lifetime,
		}
		ackRaw, err := ack.MarshalAuthenticated(careOfAddr, correspondentAddr, kbm, cn.alg)
		if err != nil {
			return nil, err
		}
		if err := SetChecksum(ackRaw, correspondentAddr, careOfAddr); err != nil {
			return nil, err
		}
		result.Acknowledgement = ack
		result.AcknowledgementBytes = ackRaw
	}
	return result, nil
}

func (cn *CorrespondentNode) hasTestRecord(path testPath, address netip.Addr, index uint16) bool {
	key := testRecordKey{path: path, address: address, nonceIndex: index}
	record, ok := cn.tests[key]
	if !ok {
		return false
	}
	return cn.now().Before(record.expires)
}

func (cn *CorrespondentNode) purgeExpiredTests(now time.Time) {
	for key, record := range cn.tests {
		if !now.Before(record.expires) {
			delete(cn.tests, key)
		}
	}
}

func normalizeUnicastIPv6(addr netip.Addr) (netip.Addr, error) {
	if err := validateIPv6Address(addr); err != nil {
		return netip.Addr{}, err
	}
	if addr.IsMulticast() {
		return netip.Addr{}, fmt.Errorf("%w: multicast address %s", ErrInvalidIPv6Address, addr)
	}
	if addr.IsUnspecified() {
		return netip.Addr{}, fmt.Errorf("%w: unspecified address", ErrInvalidIPv6Address)
	}
	return addr.WithZone(""), nil
}

// sequenceGreaterThan implements the RFC 1982 serial-number comparison used for
// the 16-bit Binding Update sequence space. Exactly half the space apart is
// treated as ambiguous and therefore not greater.
func sequenceGreaterThan(a, b uint16) bool {
	return uint16(a-b) != 0 && uint16(a-b) < 1<<15
}
