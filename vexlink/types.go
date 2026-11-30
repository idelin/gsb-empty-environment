package vexlink

// This package implements an importable, independently re-checkable VEX
// acceptance toolchain for a Go release host. It consumes only signed,
// declarative inputs (symbol summaries and link manifests) and never executes
// any object, archive or produced image.

// Symbol classification exported by an object.
const (
	// SymbolStrong is an ordinary strong (global) exported definition.
	SymbolStrong = "strong"
	// SymbolWeak is a weak exported definition. A strong definition of the
	// same name, once present in the link, overrides every weak one.
	SymbolWeak = "weak"
	// SymbolGroup is a member of a same-group choose-one (COMDAT-like)
	// definition. All symbols that share a group name must be selected as a
	// single unit; per-symbol favorable mixing is illegal.
	SymbolGroup = "group"
)

// Reference kinds recorded by the compiler/linker summary.
const (
	// RefDirect is an ordinary static undefined symbol reference.
	RefDirect = "direct"
	// RefWeak is a weak undefined reference. It never forces extraction and
	// may legitimately remain unbound.
	RefWeak = "weak"
	// RefIndirect is a reference that only materialises when the object is
	// actually linked (for example a call reached via relocation data). It
	// cannot be seen from the symbol name alone and is only honoured for
	// retained objects.
	RefIndirect = "indirect"
)

// Hex is a byte slice rendered as lowercase hexadecimal in JSON.
type Hex []byte

// ObjectID identifies an object independently of symbol names. Two objects
// that happen to export the same symbol name are distinct unless their
// compiler identity, source digest and compilation configuration all match.
type ObjectID struct {
	Compiler   string `json:"compiler"`
	Source     Hex    `json:"source"`
	CompileCfg Hex    `json:"compile_cfg"`
}

// SymbolDef is one exported definition of an object.
type SymbolDef struct {
	Name  string `json:"name"`
	Kind  string `json:"kind"`
	Group string `json:"group,omitempty"`
}

// Reference is one undefined reference recorded for an object.
type Reference struct {
	Name string `json:"name"`
	Kind string `json:"kind"`
	// When is an optional build-tag predicate. The reference is active only
	// if the condition evaluates to true for the candidate configuration.
	When string `json:"when,omitempty"`
}

// ObjectSummary is the signed symbol summary of one compiled object.
type ObjectSummary struct {
	ObjectID ObjectID    `json:"object_id"`
	Defines  []SymbolDef `json:"defs"`
	Refs     []Reference `json:"refs"`
}

// ArchiveMember is one member of an ordered archive.
type ArchiveMember struct {
	// MemberDigest identifies the member bytes and is the stable key that
	// lets the same member share one signed summary across configurations.
	MemberDigest Hex `json:"member_digest"`
	// ObjectID must equal the object identity of the signed object summary
	// found under MemberDigest.
	ObjectID ObjectID `json:"object_id"`
}

// ArchiveManifest is the signed ordered listing of an archive.
type ArchiveManifest struct {
	ArchiveID string          `json:"archive_id"`
	Members   []ArchiveMember `json:"members"`
}

// ArchiveGroup is one ordered scanning group of the link. Each group is
// scanned in order and the scan repeats until a fixpoint, because extracted
// members may introduce new unresolved references.
type ArchiveGroup struct {
	ArchiveID string `json:"archive_id"`
}

// EntryRef is one root reference supplied by the host entry objects.
type EntryRef struct {
	Name string `json:"name"`
	Kind string `json:"kind"`
	When string `json:"when,omitempty"`
}

// CandidateConfig is the signed description of one deployable build
// configuration (for example GOOS/GOARCH plus build tags).
type CandidateConfig struct {
	Digest Hex      `json:"digest"`
	Name   string   `json:"name"`
	Tags   []string `json:"tags"`
}

// LinkManifest binds entry roots, ordered archive groups, conditionals,
// signed candidate configurations and vulnerability marks together.
type LinkManifest struct {
	ManifestID    string         `json:"manifest_id"`
	Entries       []EntryRef     `json:"entries"`
	Groups        []ArchiveGroup `json:"groups"`
	ConfigDigests []Hex          `json:"config_digests"`
	// AllowedDigests is the deployer's allow-list. A configuration outside
	// this list is not a legal deployment and is reported but not accepted.
	AllowedDigests []Hex `json:"allowed_digests"`
	// MarkedObjects are object identities registered as vulnerable. Matching
	// is by full ObjectID, never by symbol name.
	MarkedObjects []ObjectID `json:"marked_objects"`
}

// Envelope wraps a canonical-JSON payload together with its detached
// signature. Signature is over the exact bytes of Payload.
type Envelope struct {
	ContentType string `json:"content_type"`
	SignerID    string `json:"signer_id"`
	Payload     Hex    `json:"payload"`
	Signature   Hex    `json:"signature"`
}

// TrustStore lists the signers accepted for each signed material type.
type TrustStore struct {
	CompilerVEXKeys map[string]Hex `json:"compiler_vex_keys"`
	ArchiverKeys    map[string]Hex `json:"archiver_keys"`
	HostKeys        map[string]Hex `json:"host_keys"`
	VEXKeys         map[string]Hex `json:"vex_keys"`
}

// Evidence is the full, self-contained signed input set handed to the
// acceptor. The same archive member may appear in several archives and is
// represented by a single shared summary keyed by its member digest.
type Evidence struct {
	Trust     TrustStore          `json:"trust"`
	Summaries map[string]Envelope `json:"object_summaries"`
	Archives  map[string]Envelope `json:"archive_manifests"`
	Configs   map[string]Envelope `json:"configs"`
	Link      Envelope            `json:"link_manifest"`
}
