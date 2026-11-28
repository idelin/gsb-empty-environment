package nsec3

import (
	"bytes"
	"fmt"
	"sort"
)

// RRset describes the RR types owned by a name in an authoritative zone.
// An empty type set represents an explicit empty non-terminal. TypeNames may
// be used instead of, or in addition to, numeric Types.
type RRset struct {
	Name      string
	Types     []uint16
	TypeNames []string
	IsENT     bool
}

// ZoneOptions controls NSEC3 chain construction for a zone.
type ZoneOptions struct {
	Salt          []byte
	Iterations    uint16
	OptOut        bool
	MaxIterations uint16
}

func (o ZoneOptions) params() NSEC3Params {
	return NSEC3Params{Salt: append([]byte(nil), o.Salt...), Iterations: o.Iterations}
}

// Zone is an authoritative NSEC3 chain. Records are sorted by their binary
// owner hashes and form one closed ring: the last record's NextHash wraps to
// the first record's OwnerHash.
type Zone struct {
	Apex                string
	Params              NSEC3Params
	OptOut              bool
	Records             []NSEC3Record
	Omitted             []string
	UnsignedDelegations []string

	maxIterations uint16
	byName        map[string]int
	byHash        map[string]int
	typesByName   map[string]TypeBitmap
}

type buildNode struct {
	name  domainName
	types TypeBitmap
}

type delegationState struct {
	name   domainName
	secure bool
}

// BuildZone constructs a closed NSEC3 chain from all RRsets in a zone. It
// automatically inserts empty non-terminals. With Opt-Out enabled, unsigned
// delegations and empty non-terminals derived only from those delegations are
// omitted from the chain, as permitted by RFC 5155.
func BuildZone(apex string, rrsets []RRset, params NSEC3Params, optOut ...bool) (*Zone, error) {
	options := ZoneOptions{Salt: params.Salt, Iterations: params.Iterations}
	if len(optOut) > 0 {
		options.OptOut = optOut[0]
	}
	return BuildZoneWithOptions(apex, rrsets, options)
}

// BuildNSEC3Chain is an alias for BuildZone.
func BuildNSEC3Chain(apex string, rrsets []RRset, params NSEC3Params, optOut ...bool) (*Zone, error) {
	return BuildZone(apex, rrsets, params, optOut...)
}

// BuildZoneWithOptions constructs a zone with explicit Opt-Out and iteration
// limit settings.
func BuildZoneWithOptions(apex string, rrsets []RRset, options ZoneOptions) (*Zone, error) {
	apexName, err := parseName(apex)
	if err != nil {
		return nil, err
	}
	if len(apexName.labels) > 0 && string(apexName.labels[0]) == "*" {
		return nil, fmt.Errorf("nsec3: zone apex cannot be a wildcard")
	}
	if options.MaxIterations == 0 {
		options.MaxIterations = DefaultMaxIterations
	}
	if options.Iterations > options.MaxIterations {
		return nil, fmt.Errorf("%w: %d > %d", ErrIterationsTooHigh, options.Iterations, options.MaxIterations)
	}
	if len(options.Salt) > 255 {
		return nil, fmt.Errorf("%w: salt exceeds 255 octets", ErrInvalidNSEC3)
	}

	explicit := make(map[string]buildNode)
	for _, rr := range rrsets {
		name, err := parseName(rr.Name)
		if err != nil {
			return nil, fmt.Errorf("nsec3: RRset %q: %w", rr.Name, err)
		}
		if !name.isSubdomainOf(apexName) {
			return nil, fmt.Errorf("nsec3: RRset %q is outside zone %q", rr.Name, apexName.String())
		}
		types, err := rr.resolveTypes()
		if err != nil {
			return nil, fmt.Errorf("nsec3: RRset %q: %w", rr.Name, err)
		}
		key := name.key()
		if existing, ok := explicit[key]; ok {
			existing.types = unionTypes(existing.types, types)
			explicit[key] = existing
		} else {
			explicit[key] = buildNode{name: name, types: types}
		}
	}

	delegations := make(map[string]delegationState)
	for key, node := range explicit {
		if !node.name.equal(apexName) && node.types.Has(TypeNS) {
			delegations[key] = delegationState{name: node.name, secure: node.types.Has(TypeDS)}
		}
	}

	// authoritativeExplicit excludes glue and any other data below a zone cut.
	// The delegation point itself remains authoritative parent-side data.
	authoritativeExplicit := make(map[string]buildNode)
	for key, node := range explicit {
		if _, underCut := strictDelegationAncestor(node.name, apexName, delegations); underCut {
			continue
		}
		authoritativeExplicit[key] = node
	}

	universe := make(map[string]buildNode)
	addUniverse := func(node buildNode) {
		current := node.name
		first := true
		for {
			key := current.key()
			if first {
				universe[key] = node
			} else if _, ok := universe[key]; !ok {
				universe[key] = buildNode{name: current}
			}
			first = false
			if current.equal(apexName) {
				break
			}
			parent, ok := current.parent()
			if !ok {
				break
			}
			current = parent
		}
	}
	apexKey := apexName.key()
	universe[apexKey] = buildNode{name: apexName, types: explicit[apexKey].types}
	for _, node := range authoritativeExplicit {
		addUniverse(node)
	}

	pureCache := make(map[string]bool)
	var pureUnsignedDerived func(buildNode) bool
	pureUnsignedDerived = func(node buildNode) bool {
		key := node.name.key()
		if pure, ok := pureCache[key]; ok {
			return pure
		}
		hasUnsigned := false
		pure := true
		for descendantKey, descendant := range authoritativeExplicit {
			if !descendant.name.strictSubdomainOf(node.name) {
				continue
			}
			if delegation, ok := delegations[descendantKey]; ok && !delegation.secure {
				hasUnsigned = true
				continue
			}
			if len(descendant.types) != 0 || !pureUnsignedDerived(descendant) {
				pure = false
				break
			}
		}
		pure = pure && hasUnsigned
		pureCache[key] = pure
		return pure
	}

	required := make(map[string]buildNode)
	if !options.OptOut {
		for key, node := range universe {
			required[key] = node
		}
	} else {
		required[apexKey] = buildNode{name: apexName, types: explicit[apexKey].types}
		for key, node := range authoritativeExplicit {
			if node.name.equal(apexName) {
				continue
			}
			if delegation, ok := delegations[key]; ok && !delegation.secure {
				// An unsigned delegation may be omitted with Opt-Out.
				continue
			}
			if len(node.types) != 0 || !pureUnsignedDerived(node) {
				required[key] = node
			}
		}
		// Add ancestors required by signed data, secure delegations, or names
		// that own RRsets. Pure unsigned-delegation-derived ENTs are not added.
		seeds := make([]buildNode, 0, len(required))
		for _, node := range required {
			seeds = append(seeds, node)
		}
		for _, seed := range seeds {
			current := seed.name
			for !current.equal(apexName) {
				parent, ok := current.parent()
				if !ok {
					break
				}
				current = parent
				key := current.key()
				if _, ok := required[key]; !ok {
					required[key] = buildNode{name: current}
				}
			}
		}
	}

	omitted := make([]string, 0)
	if options.OptOut {
		for key, node := range universe {
			if _, ok := required[key]; !ok {
				omitted = append(omitted, node.name.String())
			}
		}
		sort.Slice(omitted, func(i, j int) bool {
			a, _ := parseName(omitted[i])
			b, _ := parseName(omitted[j])
			return bytes.Compare(a.wire(), b.wire()) < 0
		})
	}

	insecure := make([]string, 0)
	for key, delegation := range delegations {
		if _, authoritative := authoritativeExplicit[key]; authoritative && !delegation.secure {
			insecure = append(insecure, delegation.name.String())
		}
	}
	sort.Slice(insecure, func(i, j int) bool {
		a, _ := parseName(insecure[i])
		b, _ := parseName(insecure[j])
		return bytes.Compare(a.wire(), b.wire()) < 0
	})

	chainNodes := make([]buildNode, 0, len(required))
	for _, node := range required {
		chainNodes = append(chainNodes, node)
	}
	type hashedNode struct {
		node buildNode
		hash []byte
	}
	hashed := make([]hashedNode, 0, len(chainNodes))
	seenHashes := make(map[string]domainName)
	for _, node := range chainNodes {
		hash, err := HashNameWithLimit(node.name.String(), options.Salt, options.Iterations, options.MaxIterations)
		if err != nil {
			return nil, err
		}
		hashKey := string(hash)
		if previous, ok := seenHashes[hashKey]; ok {
			return nil, fmt.Errorf("nsec3: hash collision between %q and %q", previous.String(), node.name.String())
		}
		seenHashes[hashKey] = node.name
		hashed = append(hashed, hashedNode{node: node, hash: hash})
	}
	sort.Slice(hashed, func(i, j int) bool {
		return bytes.Compare(hashed[i].hash, hashed[j].hash) < 0
	})

	records := make([]NSEC3Record, len(hashed))
	byName := make(map[string]int, len(hashed))
	byHash := make(map[string]int, len(hashed))
	typesByName := make(map[string]TypeBitmap, len(hashed))
	for i, item := range hashed {
		next := hashed[(i+1)%len(hashed)].hash
		flags := uint8(0)
		if options.OptOut {
			flags = FlagOptOut
		}
		records[i] = NSEC3Record{
			OwnerHash:     append([]byte(nil), item.hash...),
			NextHash:      append([]byte(nil), next...),
			HashAlgorithm: HashAlgorithmSHA1,
			Flags:         flags,
			Iterations:    options.Iterations,
			Salt:          append([]byte(nil), options.Salt...),
			Types:         append(TypeBitmap(nil), item.node.types...),
		}
		key := item.node.name.key()
		byName[key] = i
		byHash[string(item.hash)] = i
		typesByName[key] = append(TypeBitmap(nil), item.node.types...)
	}

	return &Zone{
		Apex:                apexName.String(),
		Params:              options.params(),
		OptOut:              options.OptOut,
		Records:             records,
		Omitted:             omitted,
		UnsignedDelegations: insecure,
		maxIterations:       options.MaxIterations,
		byName:              byName,
		byHash:              byHash,
		typesByName:         typesByName,
	}, nil
}

func (rr RRset) resolveTypes() (TypeBitmap, error) {
	if rr.IsENT && (len(rr.Types) != 0 || len(rr.TypeNames) != 0) {
		return nil, fmt.Errorf("explicit ENT cannot carry RR types")
	}
	types := append([]uint16(nil), rr.Types...)
	for _, typeName := range rr.TypeNames {
		value, err := ParseType(typeName)
		if err != nil {
			return nil, err
		}
		types = append(types, value)
	}
	return normalizeTypes(types), nil
}

func unionTypes(a, b TypeBitmap) TypeBitmap {
	if len(a) == 0 {
		return append(TypeBitmap(nil), b...)
	}
	if len(b) == 0 {
		return append(TypeBitmap(nil), a...)
	}
	all := make([]uint16, 0, len(a)+len(b))
	all = append(all, a...)
	all = append(all, b...)
	return normalizeTypes(all)
}

func strictDelegationAncestor(name, apex domainName, delegations map[string]delegationState) (delegationState, bool) {
	current, ok := name.parent()
	for ok && current.isSubdomainOf(apex) {
		if delegation, found := delegations[current.key()]; found {
			return delegation, true
		}
		if current.equal(apex) {
			break
		}
		current, ok = current.parent()
	}
	return delegationState{}, false
}

// BuildZoneFromMap is a convenience wrapper for callers that already have a
// name-to-types map.
func BuildZoneFromMap(apex string, rrsets map[string][]uint16, params NSEC3Params, optOut ...bool) (*Zone, error) {
	keys := make([]string, 0, len(rrsets))
	for name := range rrsets {
		keys = append(keys, name)
	}
	sort.Strings(keys)
	input := make([]RRset, 0, len(keys))
	for _, name := range keys {
		input = append(input, RRset{Name: name, Types: rrsets[name]})
	}
	return BuildZone(apex, input, params, optOut...)
}

// ZoneBuilder is a fluent helper for constructing an NSEC3 zone.
type ZoneBuilder struct {
	apex    string
	options ZoneOptions
	rrsets  []RRset
}

// NewZoneBuilder creates a builder for apex with the given NSEC3 parameters.
func NewZoneBuilder(apex string, salt []byte, iterations uint16) *ZoneBuilder {
	return &ZoneBuilder{
		apex: apex,
		options: ZoneOptions{
			Salt:       append([]byte(nil), salt...),
			Iterations: iterations,
		},
	}
}

// SetOptOut enables or disables the Opt-Out flag.
func (b *ZoneBuilder) SetOptOut(enabled bool) *ZoneBuilder {
	b.options.OptOut = enabled
	return b
}

// SetMaxIterations sets the hash iteration limit used while building.
func (b *ZoneBuilder) SetMaxIterations(max uint16) *ZoneBuilder {
	b.options.MaxIterations = max
	return b
}

// AddRRset adds an RRset (or explicit ENT when its type set is empty).
func (b *ZoneBuilder) AddRRset(rr RRset) *ZoneBuilder {
	b.rrsets = append(b.rrsets, rr)
	return b
}

// Add adds an RRset with numeric type codes.
func (b *ZoneBuilder) Add(name string, types ...uint16) *ZoneBuilder {
	return b.AddRRset(RRset{Name: name, Types: append([]uint16(nil), types...)})
}

// AddTypeNames adds an RRset using mnemonic type names.
func (b *ZoneBuilder) AddTypeNames(name string, types ...string) *ZoneBuilder {
	return b.AddRRset(RRset{Name: name, TypeNames: append([]string(nil), types...)})
}

// AddENT adds an explicit empty non-terminal.
func (b *ZoneBuilder) AddENT(name string) *ZoneBuilder {
	return b.AddRRset(RRset{Name: name, IsENT: true})
}

// Build builds the zone.
func (b *ZoneBuilder) Build() (*Zone, error) {
	return BuildZoneWithOptions(b.apex, b.rrsets, b.options)
}

// NSEC3Records returns a deep copy of the chain.
func (z *Zone) NSEC3Records() []NSEC3Record {
	out := make([]NSEC3Record, len(z.Records))
	for i := range z.Records {
		out[i] = z.Records[i].Clone()
	}
	return out
}

// RecordForName returns the NSEC3 record for an original owner name.
func (z *Zone) RecordForName(name string) (*NSEC3Record, bool) {
	n, err := parseName(name)
	if err != nil {
		return nil, false
	}
	i, ok := z.byName[n.key()]
	if !ok {
		return nil, false
	}
	return &z.Records[i], true
}

// RecordForHash returns the NSEC3 record whose owner hash is exactly hash.
func (z *Zone) RecordForHash(hash []byte) (*NSEC3Record, bool) {
	i, ok := z.byHash[string(hash)]
	if !ok {
		return nil, false
	}
	return &z.Records[i], true
}

// NodeTypes returns the type bitmap at an original owner name.
func (z *Zone) NodeTypes(name string) (TypeBitmap, bool) {
	n, err := parseName(name)
	if err != nil {
		return nil, false
	}
	types, ok := z.typesByName[n.key()]
	return append(TypeBitmap(nil), types...), ok
}

// HashName hashes a name with this zone's NSEC3 parameters.
func (z *Zone) HashName(name string) ([]byte, error) {
	max := z.maxIterations
	if max == 0 {
		max = DefaultMaxIterations
	}
	return HashNameWithLimit(name, z.Params.Salt, z.Params.Iterations, max)
}

// NewVerifier returns a verifier aware of this zone's Opt-Out delegation
// metadata.
func (z *Zone) NewVerifier() (*Verifier, error) {
	return NewVerifier(z.Apex, z.Params, z.Records, VerifierOptions{
		MaxIterations:       z.maxIterations,
		UnsignedDelegations: z.UnsignedDelegations,
	})
}

// VerifyNXDOMAIN verifies an NXDOMAIN proof against this zone's chain.
func (z *Zone) VerifyNXDOMAIN(qname string) (*NXDOMAINProof, error) {
	v, err := z.NewVerifier()
	if err != nil {
		return nil, err
	}
	return v.VerifyNXDOMAIN(qname)
}

// VerifyNODATA verifies an exact-match or Opt-Out NODATA proof.
func (z *Zone) VerifyNODATA(qname string, qtype uint16, options ...NODATAOptions) (*NODATAProof, error) {
	v, err := z.NewVerifier()
	if err != nil {
		return nil, err
	}
	return v.VerifyNODATA(qname, qtype, options...)
}

// VerifyWildcardAnswer verifies a wildcard-expanded positive answer.
func (z *Zone) VerifyWildcardAnswer(qname string, qtype uint16) (*WildcardProof, error) {
	v, err := z.NewVerifier()
	if err != nil {
		return nil, err
	}
	return v.VerifyWildcardAnswer(qname, qtype)
}

// VerifyWildcardNODATA verifies a wildcard-expanded NODATA answer.
func (z *Zone) VerifyWildcardNODATA(qname string, qtype uint16) (*WildcardProof, error) {
	v, err := z.NewVerifier()
	if err != nil {
		return nil, err
	}
	return v.VerifyWildcardNODATA(qname, qtype)
}

// VerifyDenial classifies and verifies the applicable denial proof.
func (z *Zone) VerifyDenial(qname string, qtype uint16, options ...NODATAOptions) (*DenialProof, error) {
	v, err := z.NewVerifier()
	if err != nil {
		return nil, err
	}
	return v.VerifyDenial(qname, qtype, options...)
}
