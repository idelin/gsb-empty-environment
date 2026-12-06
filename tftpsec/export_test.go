package tftpsec_test

import (
	"bytes"
	"net"
	"os"
	"path/filepath"
	"testing"

	tftpsec "formal.local/w07-29b95034f3/tftpsec"
)

// TestExternalPackageAPI exercises only the exported surface, proving the
// package is importable and usable by a server in another package.
func TestExternalPackageAPI(t *testing.T) {
	root := t.TempDir()
	if err := os.WriteFile(filepath.Join(root, "fw.bin"), []byte("firmware-image"), 0o644); err != nil {
		t.Fatal(err)
	}
	fsys, err := tftpsec.NewRootFS(root)
	if err != nil {
		t.Fatalf("NewRootFS: %v", err)
	}
	pol := tftpsec.DefaultPolicy()
	pol.MaxAmplifyRatio = 1_000_000
	engine, err := tftpsec.NewEngine(tftpsec.Config{Policy: pol, FS: fsys})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	t.Cleanup(func() { _ = engine.Close() })

	peer := tftpsec.Peer{IP: net.ParseIP("127.0.0.1"), Port: 45000}
	rrq := tftpsec.MustEncode(&tftpsec.Packet{
		Opcode:   tftpsec.OpRRQ,
		Filename: "fw.bin",
		Mode:     tftpsec.ModeOctet,
		Options:  []tftpsec.Option{{Key: "blksize", Value: "64"}},
	})
	replies := engine.Handle(peer, rrq)
	if len(replies) != 1 {
		t.Fatalf("RRQ replies = %d", len(replies))
	}
	oack, err := tftpsec.Parse(replies[0])
	if err != nil {
		t.Fatal(err)
	}
	if oack.Opcode != tftpsec.OpOACK {
		t.Fatalf("first reply opcode = %d, want OACK", oack.Opcode)
	}

	ack0 := tftpsec.MustEncode(&tftpsec.Packet{Opcode: tftpsec.OpACK, Block: 0})
	dataReplies := engine.Handle(peer, ack0)
	if len(dataReplies) != 1 {
		t.Fatalf("ACK0 replies = %d", len(dataReplies))
	}
	data, err := tftpsec.Parse(dataReplies[0])
	if err != nil {
		t.Fatal(err)
	}
	if data.Opcode != tftpsec.OpDATA || data.Block != 1 || !bytes.Equal(data.Data, []byte("firmware-image")) {
		t.Fatalf("DATA = opcode %d block %d payload %q", data.Opcode, data.Block, data.Data)
	}

	// Public path guard rejects traversal.
	if _, err := tftpsec.ResolvePath(root, "../escape"); err == nil {
		t.Fatal("ResolvePath allowed traversal via exported API")
	}
	if err := tftpsec.ValidateFilename("ok.bin"); err != nil {
		t.Fatalf("ValidateFilename benign: %v", err)
	}

	// Public option validation rejects duplicate smuggling.
	if _, err := tftpsec.ValidateOptions([]tftpsec.Option{
		{Key: "blksize", Value: "64"},
		{Key: "BLKSIZE", Value: "1024"},
	}, pol, false); err == nil {
		t.Fatal("duplicate option smuggling accepted via exported API")
	}

	// Cross-TID ACK from another port yields ERROR code 5.
	other := tftpsec.Peer{IP: net.ParseIP("127.0.0.1"), Port: 45001}
	ack1 := tftpsec.MustEncode(&tftpsec.Packet{Opcode: tftpsec.OpACK, Block: 1})
	hijack := engine.Handle(other, ack1)
	if len(hijack) != 1 {
		t.Fatalf("cross-TID replies = %d", len(hijack))
	}
	errPkt, err := tftpsec.Parse(hijack[0])
	if err != nil {
		t.Fatal(err)
	}
	if errPkt.Opcode != tftpsec.OpERROR || errPkt.ErrCode != tftpsec.ErrCodeUnknownTID {
		t.Fatalf("cross-TID reply = %+v", errPkt)
	}
}
