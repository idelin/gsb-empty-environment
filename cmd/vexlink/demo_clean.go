package main

import (
	"fmt"
	"os"
	"path/filepath"

	"formal.local/w01-49fd3dbdd9/vexlink"
)

// demoClean builds a small artifact where the marked object exists in the
// archive but no entry route extracts it. Independent verification therefore
// accepts the "not_affected" claim.
func demoClean(args []string) error {
	if len(args) != 1 {
		return fmt.Errorf("demo-clean requires <out-dir>")
	}
	outDir := args[0]
	if err := os.MkdirAll(outDir, 0o755); err != nil {
		return err
	}

	compiler, _ := vexlink.GenerateKey("compiler-clean")
	archiver, _ := vexlink.GenerateKey("archiver-clean")
	host, _ := vexlink.GenerateKey("host-clean")
	vexKey, _ := vexlink.GenerateKey("vex-clean")

	trust := vexlink.TrustStore{
		CompilerVEXKeys: map[string]vexlink.Hex{compiler.ID: vexlink.Hex(compiler.Public)},
		ArchiverKeys:    map[string]vexlink.Hex{archiver.ID: vexlink.Hex(archiver.Public)},
		HostKeys:        map[string]vexlink.Hex{host.ID: vexlink.Hex(host.Public)},
		VEXKeys:         map[string]vexlink.Hex{vexKey.ID: vexlink.Hex(vexKey.Public)},
	}

	app := objectID("go", 0x21, 0x10)
	leaf := objectID("go", 0x22, 0x10)
	marked := objectID("go", 0x23, 0x10)

	summaries := map[string]vexlink.Envelope{}
	putSummary := func(digest byte, summary vexlink.ObjectSummary) error {
		env, err := vexlink.SignEnvelope(vexlink.TypeObjectSummary, compiler.ID, summary, compiler.Private)
		if err != nil {
			return err
		}
		summaries[toHexKey(vexlink.Hex{digest})] = env
		return nil
	}
	if err := putSummary(0x31, vexlink.ObjectSummary{
		ObjectID: app,
		Defines:  []vexlink.SymbolDef{strong("main")},
		Refs:     []vexlink.Reference{direct("Leaf")},
	}); err != nil {
		return err
	}
	if err := putSummary(0x32, vexlink.ObjectSummary{ObjectID: leaf, Defines: []vexlink.SymbolDef{strong("Leaf")}}); err != nil {
		return err
	}
	if err := putSummary(0x33, vexlink.ObjectSummary{ObjectID: marked, Defines: []vexlink.SymbolDef{strong("Orphan")}}); err != nil {
		return err
	}

	archiveManifest := vexlink.ArchiveManifest{ArchiveID: "clean-lib", Members: []vexlink.ArchiveMember{
		member(0x31, app), member(0x32, leaf), member(0x33, marked),
	}}
	archiveEnv, err := vexlink.SignEnvelope(vexlink.TypeArchiveManifest, archiver.ID, archiveManifest, archiver.Private)
	if err != nil {
		return err
	}

	cfg := vexlink.CandidateConfig{Digest: vexlink.Hex{0xC1}, Name: "linux-arm64", Tags: []string{"linux", "arm64"}}
	cfgEnv, err := vexlink.SignEnvelope(vexlink.TypeCandidateConfig, host.ID, cfg, host.Private)
	if err != nil {
		return err
	}
	link := vexlink.LinkManifest{
		ManifestID:     "clean-manifest",
		Entries:        []vexlink.EntryRef{{Name: "main", Kind: vexlink.RefDirect}},
		Groups:         []vexlink.ArchiveGroup{{ArchiveID: "clean-lib"}},
		ConfigDigests:  []vexlink.Hex{{0xC1}},
		AllowedDigests: []vexlink.Hex{{0xC1}},
		MarkedObjects:  []vexlink.ObjectID{marked},
	}
	linkEnv, err := vexlink.SignEnvelope(vexlink.TypeLinkManifest, host.ID, link, host.Private)
	if err != nil {
		return err
	}

	evidence := &vexlink.Evidence{
		Trust:     trust,
		Summaries: summaries,
		Archives:  map[string]vexlink.Envelope{"clean-lib": archiveEnv},
		Configs:   map[string]vexlink.Envelope{toHexKey(cfg.Digest): cfgEnv},
		Link:      linkEnv,
	}
	certEnv, cert, err := vexlink.BuildCertificate(evidence, vexKey.ID, vexKey.Private)
	if err != nil {
		return err
	}
	if err := writeJSON(filepath.Join(outDir, "evidence.json"), evidence); err != nil {
		return err
	}
	if err := writeJSON(filepath.Join(outDir, "certificate.json"), certEnv); err != nil {
		return err
	}
	return writeJSON(filepath.Join(outDir, "certificate-readable.json"), cert)
}
