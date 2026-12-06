package sqrl_test

import (
	"crypto/ed25519"
	"crypto/rand"
	"encoding/base64"
	"errors"
	"testing"
	"time"

	"formal.local/w07-78243a4f05/sqrl"
)

func externalB64(b []byte) string { return base64.RawURLEncoding.EncodeToString(b) }

// TestPublicAPIFullLogin exercises only the exported surface, proving the
// package is importable and usable from an external identity gateway.
func TestPublicAPIFullLogin(t *testing.T) {
	idPub, idPriv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	vukPub, vukPriv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}

	engine := sqrl.NewEngine(sqrl.WithNutTTL(time.Minute))
	if _, err := engine.ProvisionAccount(idPub, vukPub); err != nil {
		t.Fatalf("ProvisionAccount: %v", err)
	}
	gateway := sqrl.NewHTTPGateway(engine)
	if gateway.Engine != engine {
		t.Fatal("gateway should wrap the engine")
	}

	const ip = "203.0.113.9"
	challenge, err := engine.MintChallenge(ip)
	if err != nil {
		t.Fatalf("MintChallenge: %v", err)
	}
	clientEncoded := externalB64([]byte("ver=1\r\ncmd=ident\r\nidk=" + externalB64(idPub)))
	ids := externalB64(ed25519.Sign(idPriv, sqrl.SigningBytes(clientEncoded, challenge.Server)))

	outcome, err := engine.Process(sqrl.Request{
		Client:   clientEncoded,
		Server:   challenge.Server,
		IDS:      ids,
		ClientIP: ip,
	})
	if err != nil {
		t.Fatalf("Process login: %v", err)
	}
	if want := sqrl.TIFIDMatch | sqrl.TIFIPMatched; outcome.TIF != want {
		t.Fatalf("TIF = %s, want %s", outcome.TIF, want)
	}
	if !outcome.Authenticated || outcome.Session == nil {
		t.Fatal("expected authenticated session")
	}
	if outcome.Server == "" {
		t.Fatal("expected next-hop server ticket")
	}

	// Replay is blocked through the public sentinel.
	_, err = engine.Process(sqrl.Request{
		Client: clientEncoded, Server: challenge.Server, IDS: ids, ClientIP: ip,
	})
	if !errors.Is(err, sqrl.ErrNutReplay) {
		t.Fatalf("replay error = %v, want sqrl.ErrNutReplay", err)
	}

	// Sensitive unlock path through the public API: disable, then enable with
	// a URS signed by the registered VUK.
	disableChallenge, _ := engine.MintChallenge(ip)
	disableClient := externalB64([]byte("ver=1\r\ncmd=disable\r\nidk=" + externalB64(idPub)))
	disableIDS := externalB64(ed25519.Sign(idPriv, sqrl.SigningBytes(disableClient, disableChallenge.Server)))
	if _, err := engine.Process(sqrl.Request{
		Client: disableClient, Server: disableChallenge.Server, IDS: disableIDS, ClientIP: ip,
	}); err != nil {
		t.Fatalf("disable: %v", err)
	}

	enableChallenge, _ := engine.MintChallenge(ip)
	enableClient := externalB64([]byte("ver=1\r\ncmd=enable\r\nidk=" + externalB64(idPub)))
	enablePre := sqrl.SigningBytes(enableClient, enableChallenge.Server)
	enableIDS := externalB64(ed25519.Sign(idPriv, enablePre))
	urs := externalB64(ed25519.Sign(vukPriv, enablePre))
	enableOut, err := engine.Process(sqrl.Request{
		Client: enableClient, Server: enableChallenge.Server, IDS: enableIDS, URS: urs, ClientIP: ip,
	})
	if err != nil {
		t.Fatalf("enable with valid URS: %v", err)
	}
	if enableOut.TIF.Has(sqrl.TIFSQRLDisabled) {
		t.Fatalf("enabled account must clear disabled TIF bit: %s", enableOut.TIF)
	}
	if account, ok := engine.AccountByIDK(idPub); !ok || account.Status != sqrl.StatusActive {
		t.Fatalf("account after enable: %+v ok=%v", account, ok)
	}

	if parsed, err := sqrl.ParseTIF("0080"); err != nil || parsed != sqrl.TIFClientFailure {
		t.Fatalf("ParseTIF: %v %v", parsed, err)
	}
}
