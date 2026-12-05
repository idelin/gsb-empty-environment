package aceoscore

import (
	"bytes"
	"strings"
)

// OSCORE_Input_Material CBOR labels registered by RFC 9203 Section 3.2
// (IANA "OSCORE Security Context Parameters" / ACE OSCORE parameters).
const (
	OSMatLabelID        uint64 = 0 // id: OSCORE Input Material identifier (bstr)
	OSMatLabelVersion   uint64 = 1 // version: OSCORE version (uint)
	OSMatLabelMS        uint64 = 2 // ms: Master Secret (bstr)
	OSMatLabelHKDF      uint64 = 3 // hkdf: HKDF COSE algorithm (int/tstr)
	OSMatLabelAlg       uint64 = 4 // alg: AEAD COSE algorithm (int/tstr)
	OSMatLabelSalt      uint64 = 5 // salt: input to the OSCORE Master Salt (bstr)
	OSMatLabelContextID uint64 = 6 // contextId: OSCORE ID Context (bstr)
)

// CWT confirmation key for the `osc` confirmation method (RFC 9203,
// IANA CWT Confirmation Methods registry): cnf[4] = OSCORE_Input_Material.
const CNFKeyOSC uint64 = 4

// Supported OSCORE protocol version carried in the material `version` field.
const OSCOREVersion uint64 = 2

const (
	// MinMaterialIDLen is the minimum accepted material identifier length.
	MinMaterialIDLen = 1
	// MaxMaterialIDLen is a generous sanity bound for material identifiers.
	MaxMaterialIDLen = 64
	// MinMasterSecretLen is the policy floor for the Master Secret. RFC 8613
	// requires the Master Secret to have sufficient entropy; 16 bytes matches
	// the mandatory AES-CCM-16-64-128 key size and common deployments.
	MinMasterSecretLen = 16
	// MaxMasterSecretLen sanity bound.
	MaxMasterSecretLen = 256
)

// InputMaterial is the OSCORE_Input_Material carried in the CWT cnf.osc claim
// (RFC 9203 §3.2.1). All cryptographic parameters are explicit: the RS never
// silently substitutes default algorithms for missing or unknown values.
type InputMaterial struct {
	// ID is the OSCORE Input Material identifier (CBOR label 0). It uniquely
	// identifies the material/ client binding at the RS.
	ID []byte
	// Version is the OSCORE version (label 1).
	Version uint64
	// VersionPresent reports whether the version field was encoded.
	VersionPresent bool
	// MasterSecret is the OSCORE Master Secret `ms` (label 2).
	MasterSecret []byte
	// HKDFAlg is the numeric COSE HKDF algorithm identifier (label 3).
	HKDFAlg int64
	// AEADAlg is the numeric COSE AEAD algorithm identifier (label 4).
	AEADAlg int64
	// Salt is the AS-provided input salt (label 5); it may be empty. The
	// negotiated Master Salt is Salt || N1 || N2.
	Salt []byte
	// ContextID is the OSCORE ID Context (label 6); it may be empty.
	ContextID []byte
	// Raw is the original decoded CBOR map, retained for auditing.
	Raw map[any]any
}

// ParseInputMaterial decodes an OSCORE_Input_Material CBOR map. It understands
// the normative RFC 9203 integer labels (0..6), textual field names and the
// legacy 1-based label numbering used by early profile drafts. Algorithm
// fields are validated against the known COSE registries so that label
// ambiguity cannot cause a version number to be mistaken for an algorithm.
func ParseInputMaterial(data []byte) (*InputMaterial, error) {
	v, err := DecodeCBOR(data)
	if err != nil {
		return nil, wrap(ErrMalformedMaterial, "decode OSCORE_Input_Material: %v", err)
	}
	m, err := asMap(v)
	if err != nil {
		return nil, wrap(ErrMalformedMaterial, "OSCORE_Input_Material must be a CBOR map: %v", err)
	}
	return ParseInputMaterialMap(m)
}

// ParseInputMaterialMap builds an InputMaterial from a decoded CBOR map.
func ParseInputMaterialMap(m map[any]any) (*InputMaterial, error) {
	mat := &InputMaterial{Raw: m}
	labels := detectMaterialLabels(m)

	mat.ID = pickBytes(m,
		append(append([]uint64{}, labels.id...), 1),
		[]string{"id", "Id", "ID", "clientId", "client_id"})

	if n, ok := pickUint(m, append(append([]uint64{}, labels.version...), 3), []string{"version", "Version"}); ok {
		mat.Version = n
		mat.VersionPresent = true
	}

	mat.MasterSecret = pickBytes(m,
		append(append([]uint64{}, labels.ms...), 2),
		[]string{"ms", "masterSecret", "master_secret", "MasterSecret"})

	// Algorithm resolution is target-registry aware: candidate labels are tried
	// and the first value that resolves to a known algorithm in the field's own
	// registry wins. This disambiguates canonical labels (hkdf=3, alg=4) from
	// legacy 1-based numbering (hkdf=4, alg=5) where label 3 holds the version.
	mat.HKDFAlg = pickAlg(m,
		append(append([]uint64{}, labels.hkdf...), 4, 3),
		[]string{"hkdf", "HKDF", "hkdfAlg"},
		hkdfNames, func(id int64) bool { _, ok := LookupHKDF(id); return ok })
	mat.AEADAlg = pickAlg(m,
		append(append([]uint64{}, labels.alg...), 5, 4),
		[]string{"alg", "Alg", "aead", "aeADAlg"},
		aeadNames, func(id int64) bool { _, ok := LookupAEAD(id); return ok })

	mat.Salt = pickBytes(m,
		append(append([]uint64{}, labels.salt...), 5, 6),
		[]string{"salt", "Salt", "masterSalt", "master_salt"})

	mat.ContextID = pickBytes(m,
		append(append([]uint64{}, labels.context...), 6, 7),
		[]string{"contextId", "context_id", "contextID", "idContext", "id_context"})

	return mat, nil
}

// materialLabels holds the per-field integer label candidates for a detected
// wire convention.
type materialLabels struct {
	id, version, ms, hkdf, alg, salt, context []uint64
}

// detectMaterialLabels identifies whether the map uses the normative RFC 9203
// labels (0..6) or the legacy 1-based draft numbering (id=1, version=3,
// hkdf=4, alg=5, salt=6, contextId=7; ms stays at 2). Detection is anchored
// on algorithm values resolving in the COSE registries, which cannot collide
// with the version number in well-formed maps.
func detectMaterialLabels(m map[any]any) materialLabels {
	canonical := materialLabels{
		id: []uint64{OSMatLabelID}, version: []uint64{OSMatLabelVersion},
		ms: []uint64{OSMatLabelMS}, hkdf: []uint64{OSMatLabelHKDF},
		alg: []uint64{OSMatLabelAlg}, salt: []uint64{OSMatLabelSalt},
		context: []uint64{OSMatLabelContextID},
	}
	legacy := materialLabels{
		id: []uint64{1}, version: []uint64{3},
		ms: []uint64{2}, hkdf: []uint64{4},
		alg: []uint64{5}, salt: []uint64{6}, context: []uint64{7},
	}
	if algValueKnown(m, OSMatLabelHKDF, hkdfNames, func(id int64) bool { _, ok := LookupHKDF(id); return ok }) &&
		algValueKnown(m, OSMatLabelAlg, aeadNames, func(id int64) bool { _, ok := LookupAEAD(id); return ok }) {
		return canonical
	}
	if algValueKnown(m, 4, hkdfNames, func(id int64) bool { _, ok := LookupHKDF(id); return ok }) &&
		algValueKnown(m, 5, aeadNames, func(id int64) bool { _, ok := LookupAEAD(id); return ok }) {
		return legacy
	}
	return canonical
}

func algValueKnown(m map[any]any, label uint64, names map[string]int64, known func(int64) bool) bool {
	v, ok := mapGetUint(m, label)
	if !ok {
		return false
	}
	id, ok := ResolveAlgID(v, names)
	return ok && known(id)
}

// pickUint returns the first candidate label/name whose value is an unsigned
// integer.
func pickUint(m map[any]any, labels []uint64, names []string) (uint64, bool) {
	for _, l := range labels {
		if v, ok := mapGetUint(m, l); ok {
			if n, ok := toUint64(v); ok {
				return n, true
			}
		}
	}
	for _, n := range names {
		if v, ok := mapGetStringKey(m, n); ok {
			if u, ok := toUint64(v); ok {
				return u, true
			}
		}
	}
	return 0, false
}

// Validate performs the strict security checks on the material. The policy
// controls length floors and which algorithms are accepted; a nil policy uses
// the secure defaults (RFC 8613 OSCORE suite plus SHA-512 HKDF and the
// standard COSE AEAD set).
func (m *InputMaterial) Validate(policy MaterialPolicy) error {
	if policy.MinMasterSecretLen == 0 {
		policy.MinMasterSecretLen = MinMasterSecretLen
	}
	if len(m.ID) == 0 {
		return wrap(ErrMalformedMaterial, "OSCORE_Input_Material missing required `id`")
	}
	if len(m.ID) > MaxMaterialIDLen {
		return wrap(ErrMalformedMaterial, "material `id` too long: %d bytes (max %d)", len(m.ID), MaxMaterialIDLen)
	}
	if len(m.MasterSecret) == 0 {
		return wrap(ErrMalformedMaterial, "OSCORE_Input_Material missing required `ms` Master Secret")
	}
	if len(m.MasterSecret) < policy.MinMasterSecretLen {
		return wrap(ErrMalformedMaterial, "Master Secret too short: %d bytes (minimum %d)", len(m.MasterSecret), policy.MinMasterSecretLen)
	}
	if len(m.MasterSecret) > MaxMasterSecretLen {
		return wrap(ErrMalformedMaterial, "Master Secret too long: %d bytes", len(m.MasterSecret))
	}
	if m.VersionPresent && m.Version != OSCOREVersion {
		return wrap(ErrMalformedMaterial, "unsupported OSCORE version %d (expected %d)", m.Version, OSCOREVersion)
	}
	hkdfInfo, hkdfOK := LookupHKDF(m.HKDFAlg)
	if !hkdfOK {
		return wrap(ErrUnsupportedAlgorithm, "missing or unknown HKDF algorithm identifier %d", m.HKDFAlg)
	}
	if policy.AllowedHKDF != nil && !policy.AllowedHKDF[m.HKDFAlg] {
		return wrap(ErrUnsupportedAlgorithm, "HKDF algorithm %s (%d) not allowed by RS policy", hkdfInfo.Name, m.HKDFAlg)
	}
	aeadInfo, aeadOK := LookupAEAD(m.AEADAlg)
	if !aeadOK {
		return wrap(ErrUnsupportedAlgorithm, "missing or unknown AEAD algorithm identifier %d", m.AEADAlg)
	}
	if policy.AllowedAEAD != nil && !policy.AllowedAEAD[m.AEADAlg] {
		return wrap(ErrUnsupportedAlgorithm, "AEAD algorithm %s (%d) not allowed by RS policy", aeadInfo.Name, m.AEADAlg)
	}
	if len(m.Salt) > MaxMasterSecretLen {
		return wrap(ErrMalformedMaterial, "input salt too long: %d bytes", len(m.Salt))
	}
	if len(m.ContextID) > MaxMaterialIDLen*4 {
		return wrap(ErrMalformedMaterial, "contextId too long: %d bytes", len(m.ContextID))
	}
	return nil
}

// AEAD returns the resolved AEAD parameters.
func (m *InputMaterial) AEAD() (AEADInfo, bool) { return LookupAEAD(m.AEADAlg) }

// HKDF returns the resolved HKDF parameters.
func (m *InputMaterial) HKDF() (HKDFInfo, bool) { return LookupHKDF(m.HKDFAlg) }

// MaterialPolicy constrains which material the RS accepts. Zero-value fields
// are replaced by secure defaults in Validate.
type MaterialPolicy struct {
	// MinMasterSecretLen is the minimum accepted Master Secret length.
	MinMasterSecretLen int
	// AllowedHKDF is an optional allow-list of COSE HKDF identifiers.
	AllowedHKDF map[int64]bool
	// AllowedAEAD is an optional allow-list of COSE AEAD identifiers.
	AllowedAEAD map[int64]bool
}

// DefaultMaterialPolicy accepts the RFC 8613 OSCORE algorithm suite.
func DefaultMaterialPolicy() MaterialPolicy {
	return MaterialPolicy{
		MinMasterSecretLen: MinMasterSecretLen,
		AllowedHKDF: map[int64]bool{
			AlgHKDFSHA256: true,
			AlgHKDFSHA512: true,
		},
		AllowedAEAD: map[int64]bool{
			AlgA128GCM:        true,
			AlgA192GCM:        true,
			AlgA256GCM:        true,
			AlgAESCCM1664128:  true,
			AlgAESCCM16128128: true,
			AlgAESCCM6464128:  true,
			AlgAESCCM64128128: true,
			AlgAESCCM1664256:  true,
			AlgAESCCM16128256: true,
			AlgAESCCM6464256:  true,
			AlgAESCCM64128256: true,
		},
	}
}

// EncodeMaterial encodes the material back to its canonical RFC 9203 CBOR map
// (labels 0..6), omitting optional empty fields. It is primarily useful for
// tests and for components that need to re-serialize negotiated material.
func (m *InputMaterial) Encode() []byte {
	e := NewEncoder()
	n := 4 // id, ms, hkdf, alg always present
	if m.VersionPresent {
		n++
	}
	if len(m.Salt) > 0 {
		n++
	}
	if len(m.ContextID) > 0 {
		n++
	}
	e.WriteMapHead(n)
	e.WriteUint(OSMatLabelID)
	e.WriteBytes(m.ID)
	if m.VersionPresent {
		e.WriteUint(OSMatLabelVersion)
		e.WriteUint(m.Version)
	}
	e.WriteUint(OSMatLabelMS)
	e.WriteBytes(m.MasterSecret)
	e.WriteUint(OSMatLabelHKDF)
	e.WriteInt(m.HKDFAlg)
	e.WriteUint(OSMatLabelAlg)
	e.WriteInt(m.AEADAlg)
	if len(m.Salt) > 0 {
		e.WriteUint(OSMatLabelSalt)
		e.WriteBytes(m.Salt)
	}
	if len(m.ContextID) > 0 {
		e.WriteUint(OSMatLabelContextID)
		e.WriteBytes(m.ContextID)
	}
	return e.Bytes()
}

// --- map selection helpers ---------------------------------------------------

func pickBytes(m map[any]any, labels []uint64, names []string) []byte {
	for _, l := range labels {
		if v, ok := mapGetUint(m, l); ok {
			if b, ok := toBytes(v); ok {
				return b
			}
		}
	}
	for _, n := range names {
		if v, ok := mapGetStringKey(m, n); ok {
			if b, ok := toBytes(v); ok {
				return b
			}
			if s, ok := toString(v); ok {
				return []byte(s)
			}
		}
	}
	return nil
}

// pickAlg resolves an algorithm field by trying candidate labels/names and
// accepting the first value that identifies a registered algorithm in the
// target registry. An unresolvable numeric value is retained as a fallback so
// strict validation rejects it instead of silently defaulting.
func pickAlg(m map[any]any, labels []uint64, names []string, nameMap map[string]int64, known func(int64) bool) int64 {
	var fallback int64
	haveFallback := false
	for _, l := range labels {
		v, ok := mapGetUint(m, l)
		if !ok {
			continue
		}
		if id, ok := ResolveAlgID(v, nameMap); ok {
			if known(id) {
				return id
			}
			if !haveFallback {
				fallback, haveFallback = id, true
			}
		}
		if id, ok := toInt64(v); ok && !haveFallback {
			fallback, haveFallback = id, true
		}
	}
	for _, n := range names {
		v, ok := mapGetStringKey(m, n)
		if !ok {
			continue
		}
		if id, ok := ResolveAlgID(v, nameMap); ok {
			if known(id) {
				return id
			}
			if !haveFallback {
				fallback, haveFallback = id, true
			}
			continue
		}
		if id, ok := toInt64(v); ok && !haveFallback {
			fallback, haveFallback = id, true
		}
	}
	if haveFallback {
		return fallback
	}
	return 0
}

// EqualMaterial reports whether two materials carry identical security
// parameters (used for tests and correlation).
func (m *InputMaterial) Equal(other *InputMaterial) bool {
	if m == nil || other == nil {
		return m == other
	}
	return bytes.Equal(m.ID, other.ID) &&
		m.Version == other.Version &&
		bytes.Equal(m.MasterSecret, other.MasterSecret) &&
		m.HKDFAlg == other.HKDFAlg &&
		m.AEADAlg == other.AEADAlg &&
		bytes.Equal(m.Salt, other.Salt) &&
		bytes.Equal(m.ContextID, other.ContextID)
}

// ScopeTokens splits an OAuth scope value (space-delimited per RFC 6749 /
// RFC 9200) into individual tokens.
func ScopeTokens(scope string) []string {
	return strings.Fields(scope)
}

// ContainsScope reports whether the granted scope string includes the
// required scope token using exact token matching.
func ContainsScope(granted, required string) bool {
	if required == "" {
		return true
	}
	for _, tok := range ScopeTokens(granted) {
		if tok == required {
			return true
		}
	}
	return false
}
