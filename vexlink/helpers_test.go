package vexlink

import (
	"crypto/ed25519"
	"testing"
)

type testKeys struct {
	compiler *KeyPair
	archiver *KeyPair
	host     *KeyPair
	vex      *KeyPair
}

func newTestKeys(t *testing.T) testKeys {
	t.Helper()
	compiler, err := GenerateKey("compiler-1")
	if err != nil {
		t.Fatal(err)
	}
	archiver, err := GenerateKey("archiver-1")
	if err != nil {
		t.Fatal(err)
	}
	host, err := GenerateKey("host-1")
	if err != nil {
		t.Fatal(err)
	}
	vex, err := GenerateKey("vex-1")
	if err != nil {
		t.Fatal(err)
	}
	return testKeys{compiler: compiler, archiver: archiver, host: host, vex: vex}
}

func (k testKeys) trust() TrustStore {
	return TrustStore{
		CompilerVEXKeys: map[string]Hex{k.compiler.ID: Hex(k.compiler.Public)},
		ArchiverKeys:    map[string]Hex{k.archiver.ID: Hex(k.archiver.Public)},
		HostKeys:        map[string]Hex{k.host.ID: Hex(k.host.Public)},
		VEXKeys:         map[string]Hex{k.vex.ID: Hex(k.vex.Public)},
	}
}

type fixtureBuilder struct {
	keys      testKeys
	summaries map[string]Envelope
	archives  map[string]Envelope
	configs   map[string]Envelope
}

func newFixtureBuilder(keys testKeys) *fixtureBuilder {
	return &fixtureBuilder{
		keys:      keys,
		summaries: map[string]Envelope{},
		archives:  map[string]Envelope{},
		configs:   map[string]Envelope{},
	}
}

func id(compiler string, source byte, cfg byte) ObjectID {
	return ObjectID{
		Compiler:   compiler,
		Source:     Hex{source},
		CompileCfg: Hex{cfg},
	}
}

func (b *fixtureBuilder) summary(memberDigest byte, summary ObjectSummary) {
	env, err := SignEnvelope(TypeObjectSummary, b.keys.compiler.ID, summary, b.keys.compiler.Private)
	if err != nil {
		panic(err)
	}
	b.summaries[hexKey(Hex{memberDigest})] = env
}

func (b *fixtureBuilder) archive(manifest ArchiveManifest) {
	env, err := SignEnvelope(TypeArchiveManifest, b.keys.archiver.ID, manifest, b.keys.archiver.Private)
	if err != nil {
		panic(err)
	}
	b.archives[manifest.ArchiveID] = env
}

func (b *fixtureBuilder) config(cfg CandidateConfig) {
	env, err := SignEnvelope(TypeCandidateConfig, b.keys.host.ID, cfg, b.keys.host.Private)
	if err != nil {
		panic(err)
	}
	b.configs[hexKey(cfg.Digest)] = env
}

func (b *fixtureBuilder) evidence(link LinkManifest) *Evidence {
	env, err := SignEnvelope(TypeLinkManifest, b.keys.host.ID, link, b.keys.host.Private)
	if err != nil {
		panic(err)
	}
	return &Evidence{
		Trust:     b.keys.trust(),
		Summaries: b.summaries,
		Archives:  b.archives,
		Configs:   b.configs,
		Link:      env,
	}
}

func member(digest byte, object ObjectID) ArchiveMember {
	return ArchiveMember{MemberDigest: Hex{digest}, ObjectID: object}
}

func strongDef(name string) SymbolDef { return SymbolDef{Name: name, Kind: SymbolStrong} }
func weakDef(name string) SymbolDef   { return SymbolDef{Name: name, Kind: SymbolWeak} }
func groupDef(name, group string) SymbolDef {
	return SymbolDef{Name: name, Kind: SymbolGroup, Group: group}
}

func direct(name string) Reference   { return Reference{Name: name, Kind: RefDirect} }
func weakRef(name string) Reference  { return Reference{Name: name, Kind: RefWeak} }
func indirect(name string) Reference { return Reference{Name: name, Kind: RefIndirect} }
func condRef(name, when string) Reference {
	return Reference{Name: name, Kind: RefDirect, When: when}
}

func buildAndVerify(t *testing.T, keys testKeys, in *Evidence) (*Certificate, *VerificationReport) {
	t.Helper()
	env, cert, err := BuildCertificate(in, keys.vex.ID, keys.vex.Private)
	if err != nil {
		t.Fatalf("BuildCertificate: %v", err)
	}
	report, err := VerifyCertificate(env, in)
	if err != nil {
		t.Fatalf("VerifyCertificate: %v", err)
	}
	if !jsonEqual(report.Checks, report.Checks) {
		t.Fatal("check encoding unstable")
	}
	return cert, report
}

func findResult(cert *Certificate, digest byte) *ConfigResult {
	for i := range cert.ConfigResults {
		if len(cert.ConfigResults[i].ConfigDigest) == 1 &&
			cert.ConfigResults[i].ConfigDigest[0] == digest {
			return &cert.ConfigResults[i]
		}
	}
	return nil
}

var _ = ed25519.PublicKeySize
