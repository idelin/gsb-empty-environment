package main

import (
	"fmt"
	"os"
	"path/filepath"

	"formal.local/w01-49fd3dbdd9/vexlink"
)

// demo writes a self-contained signed evidence bundle plus a VEX certificate
// into outDir. The data models the full rule set on deliberately tiny
// archives and never references an executable artifact.
func demo(args []string) error {
	if len(args) != 1 {
		return fmt.Errorf("demo requires <out-dir>")
	}
	outDir := args[0]
	if err := os.MkdirAll(outDir, 0o755); err != nil {
		return err
	}

	compiler, err := vexlink.GenerateKey("compiler-demo")
	if err != nil {
		return err
	}
	archiver, err := vexlink.GenerateKey("archiver-demo")
	if err != nil {
		return err
	}
	host, err := vexlink.GenerateKey("host-demo")
	if err != nil {
		return err
	}
	vexKey, err := vexlink.GenerateKey("vex-demo")
	if err != nil {
		return err
	}

	trust := vexlink.TrustStore{
		CompilerVEXKeys: map[string]vexlink.Hex{compiler.ID: vexlink.Hex(compiler.Public)},
		ArchiverKeys:    map[string]vexlink.Hex{archiver.ID: vexlink.Hex(archiver.Public)},
		HostKeys:        map[string]vexlink.Hex{host.ID: vexlink.Hex(host.Public)},
		VEXKeys:         map[string]vexlink.Hex{vexKey.ID: vexlink.Hex(vexKey.Public)},
	}

	summaries := map[string]vexlink.Envelope{}
	signSummary := func(digest byte, summary vexlink.ObjectSummary) {
		env, err := vexlink.SignEnvelope(vexlink.TypeObjectSummary, compiler.ID, summary, compiler.Private)
		if err != nil {
			panic(err)
		}
		summaries[toHexKey(vexlink.Hex{digest})] = env
	}

	app := objectID("go", 0x01, 0x10)
	fixed := objectID("go", 0x02, 0x10)
	vulnWeak := objectID("go", 0x03, 0x10)
	safeGroup := objectID("go", 0x04, 0x10)
	vulnGroup := objectID("go", 0x05, 0x10)
	alpha := objectID("go", 0x06, 0x10)
	beta := objectID("go", 0x07, 0x10)
	orphanVuln := objectID("go", 0x08, 0x10)
	backref := objectID("go", 0x09, 0x10)
	driver := objectID("go", 0x0A, 0x10)
	hookVuln := objectID("go", 0x0B, 0x10)

	signSummary(0x01, vexlink.ObjectSummary{ObjectID: app, Defines: []vexlink.SymbolDef{strong("main")},
		Refs: []vexlink.Reference{direct("Resolve"), direct("Open"), direct("Close"), direct("Alpha"), direct("Driver"), cond("Plugin", "cgo")}})
	signSummary(0x02, vexlink.ObjectSummary{ObjectID: fixed, Defines: []vexlink.SymbolDef{strong("Resolve"), strong("NeedFixed")}})
	signSummary(0x03, vexlink.ObjectSummary{ObjectID: vulnWeak, Defines: []vexlink.SymbolDef{weak("Resolve"), strong("NeedWeak")}})
	signSummary(0x04, vexlink.ObjectSummary{ObjectID: safeGroup, Defines: []vexlink.SymbolDef{
		group("Open", "grp"), group("Close", "grp"), strong("PickSafe"),
	}})
	signSummary(0x05, vexlink.ObjectSummary{ObjectID: vulnGroup, Defines: []vexlink.SymbolDef{
		group("Open", "grp"), group("Close", "grp"), strong("PickVuln"),
	}})
	signSummary(0x06, vexlink.ObjectSummary{ObjectID: alpha, Defines: []vexlink.SymbolDef{strong("Alpha")}, Refs: []vexlink.Reference{direct("Beta")}})
	signSummary(0x07, vexlink.ObjectSummary{ObjectID: beta, Defines: []vexlink.SymbolDef{strong("Beta")}, Refs: []vexlink.Reference{direct("Alpha")}})
	signSummary(0x08, vexlink.ObjectSummary{ObjectID: orphanVuln, Defines: []vexlink.SymbolDef{strong("Orphan")}, Refs: []vexlink.Reference{direct("Backref")}})
	signSummary(0x09, vexlink.ObjectSummary{ObjectID: backref, Defines: []vexlink.SymbolDef{strong("Backref")}, Refs: []vexlink.Reference{direct("Orphan")}})
	signSummary(0x0A, vexlink.ObjectSummary{ObjectID: driver, Defines: []vexlink.SymbolDef{strong("Driver")}, Refs: []vexlink.Reference{indirect("Hook")}})
	signSummary(0x0B, vexlink.ObjectSummary{ObjectID: hookVuln, Defines: []vexlink.SymbolDef{strong("Hook")}})
	signSummary(0x0C, vexlink.ObjectSummary{ObjectID: objectID("go", 0x0C, 0x10), Defines: []vexlink.SymbolDef{strong("Plugin")}})

	archiveManifest := vexlink.ArchiveManifest{
		ArchiveID: "demo-lib",
		Members: []vexlink.ArchiveMember{
			member(0x01, app), member(0x02, fixed), member(0x03, vulnWeak),
			member(0x04, safeGroup), member(0x05, vulnGroup),
			member(0x06, alpha), member(0x07, beta),
			member(0x08, orphanVuln), member(0x09, backref),
			member(0x0A, driver), member(0x0B, hookVuln), member(0x0C, objectID("go", 0x0C, 0x10)),
		},
	}
	archiveEnv, err := vexlink.SignEnvelope(vexlink.TypeArchiveManifest, archiver.ID, archiveManifest, archiver.Private)
	if err != nil {
		return err
	}

	configs := map[string]vexlink.Envelope{}
	nocgo := vexlink.CandidateConfig{Digest: vexlink.Hex{0xC1}, Name: "linux-arm64-nocgo", Tags: []string{"linux", "arm64"}}
	cgo := vexlink.CandidateConfig{Digest: vexlink.Hex{0xC2}, Name: "linux-arm64-cgo", Tags: []string{"linux", "arm64", "cgo"}}
	for _, cfg := range []vexlink.CandidateConfig{nocgo, cgo} {
		env, err := vexlink.SignEnvelope(vexlink.TypeCandidateConfig, host.ID, cfg, host.Private)
		if err != nil {
			return err
		}
		configs[toHexKey(cfg.Digest)] = env
	}

	link := vexlink.LinkManifest{
		ManifestID:     "demo-manifest",
		Entries:        []vexlink.EntryRef{{Name: "main", Kind: vexlink.RefDirect}},
		Groups:         []vexlink.ArchiveGroup{{ArchiveID: "demo-lib"}},
		ConfigDigests:  []vexlink.Hex{{0xC1}, {0xC2}},
		AllowedDigests: []vexlink.Hex{{0xC1}, {0xC2}},
		MarkedObjects:  []vexlink.ObjectID{vulnWeak, vulnGroup, orphanVuln, hookVuln},
	}
	linkEnv, err := vexlink.SignEnvelope(vexlink.TypeLinkManifest, host.ID, link, host.Private)
	if err != nil {
		return err
	}

	evidence := &vexlink.Evidence{
		Trust:     trust,
		Summaries: summaries,
		Archives:  map[string]vexlink.Envelope{"demo-lib": archiveEnv},
		Configs:   configs,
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
	keys := map[string]keyFile{
		"compiler": {ID: compiler.ID, Private: vexlink.Hex(compiler.Private), Public: vexlink.Hex(compiler.Public)},
		"archiver": {ID: archiver.ID, Private: vexlink.Hex(archiver.Private), Public: vexlink.Hex(archiver.Public)},
		"host":     {ID: host.ID, Private: vexlink.Hex(host.Private), Public: vexlink.Hex(host.Public)},
		"vex":      {ID: vexKey.ID, Private: vexlink.Hex(vexKey.Private), Public: vexlink.Hex(vexKey.Public)},
	}
	if err := writeJSON(filepath.Join(outDir, "keys.json"), keys); err != nil {
		return err
	}
	return writeJSON(filepath.Join(outDir, "certificate-readable.json"), cert)
}

func objectID(compiler string, source, cfg byte) vexlink.ObjectID {
	return vexlink.ObjectID{Compiler: compiler, Source: vexlink.Hex{source}, CompileCfg: vexlink.Hex{cfg}}
}

func member(digest byte, object vexlink.ObjectID) vexlink.ArchiveMember {
	return vexlink.ArchiveMember{MemberDigest: vexlink.Hex{digest}, ObjectID: object}
}

func strong(name string) vexlink.SymbolDef {
	return vexlink.SymbolDef{Name: name, Kind: vexlink.SymbolStrong}
}
func weak(name string) vexlink.SymbolDef {
	return vexlink.SymbolDef{Name: name, Kind: vexlink.SymbolWeak}
}
func group(name, groupName string) vexlink.SymbolDef {
	return vexlink.SymbolDef{Name: name, Kind: vexlink.SymbolGroup, Group: groupName}
}
func direct(name string) vexlink.Reference {
	return vexlink.Reference{Name: name, Kind: vexlink.RefDirect}
}
func indirect(name string) vexlink.Reference {
	return vexlink.Reference{Name: name, Kind: vexlink.RefIndirect}
}
func cond(name, when string) vexlink.Reference {
	return vexlink.Reference{Name: name, Kind: vexlink.RefDirect, When: when}
}

func toHexKey(h vexlink.Hex) string {
	return h.String()
}
