// Command vexlink is the offline host-side front-end for the vexlink VEX
// acceptance package. It only reads and writes signed declarations; it never
// executes an object, archive or produced image.
package main

import (
	"crypto/ed25519"
	"encoding/json"
	"fmt"
	"os"

	"formal.local/w01-49fd3dbdd9/vexlink"
)

func main() {
	if len(os.Args) < 2 {
		usage()
	}
	var err error
	switch os.Args[1] {
	case "keygen":
		err = keygen(os.Args[2:])
	case "attest":
		err = attest(os.Args[2:])
	case "verify":
		err = verify(os.Args[2:])
	case "demo":
		err = demo(os.Args[2:])
	case "demo-clean":
		err = demoClean(os.Args[2:])
	default:
		usage()
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, "vexlink:", err)
		os.Exit(1)
	}
}

func usage() {
	fmt.Fprint(os.Stderr, `vexlink - signed VEX proof acceptance for Go release hosts

usage:
  vexlink keygen <signer-id> <key-file>
  vexlink attest  <evidence.json> <signer-id> <privkey-hex> <cert-out.json>
  vexlink verify   <evidence.json> <cert-envelope.json>
  vexlink demo     <out-dir>
  vexlink demo-clean <out-dir>

All inputs are signed symbol summaries and link manifests. No binary is run.
`)
	os.Exit(2)
}

type keyFile struct {
	ID      string      `json:"id"`
	Private vexlink.Hex `json:"private"`
	Public  vexlink.Hex `json:"public"`
}

func keygen(args []string) error {
	if len(args) != 2 {
		return fmt.Errorf("keygen requires <signer-id> <key-file>")
	}
	pair, err := vexlink.GenerateKey(args[0])
	if err != nil {
		return err
	}
	return writeJSON(args[1], keyFile{
		ID:      pair.ID,
		Private: vexlink.Hex(pair.Private),
		Public:  vexlink.Hex(pair.Public),
	})
}

func attest(args []string) error {
	if len(args) != 4 {
		return fmt.Errorf("attest requires <evidence.json> <signer-id> <privkey-hex> <cert-out.json>")
	}
	evidence, err := readEvidence(args[0])
	if err != nil {
		return err
	}
	priv, err := loadPrivateKey(args[2])
	if err != nil {
		return err
	}
	env, _, err := vexlink.BuildCertificate(evidence, args[1], priv)
	if err != nil {
		return err
	}
	return writeJSON(args[3], env)
}

func verify(args []string) error {
	if len(args) != 2 {
		return fmt.Errorf("verify requires <evidence.json> <cert-envelope.json>")
	}
	evidence, err := readEvidence(args[0])
	if err != nil {
		return err
	}
	var env vexlink.Envelope
	if err := readJSON(args[1], &env); err != nil {
		return err
	}
	report, err := vexlink.VerifyCertificate(env, evidence)
	if err != nil {
		return err
	}
	pretty, _ := json.MarshalIndent(report, "", "  ")
	fmt.Println(string(pretty))
	if !report.Accepted {
		os.Exit(1)
	}
	return nil
}

func readEvidence(path string) (*vexlink.Evidence, error) {
	var evidence vexlink.Evidence
	if err := readJSON(path, &evidence); err != nil {
		return nil, err
	}
	return &evidence, nil
}

func loadPrivateKey(value string) (ed25519.PrivateKey, error) {
	if data, err := os.ReadFile(value); err == nil {
		var key keyFile
		if err := json.Unmarshal(data, &key); err != nil {
			return nil, err
		}
		if len(key.Private) != ed25519.PrivateKeySize {
			return nil, fmt.Errorf("key file %s has wrong private key length", value)
		}
		return ed25519.PrivateKey(key.Private), nil
	}
	raw, err := vexlinkDecodeHex(value)
	if err != nil {
		return nil, err
	}
	if len(raw) != ed25519.PrivateKeySize {
		return nil, fmt.Errorf("private key has wrong length")
	}
	return ed25519.PrivateKey(raw), nil
}

func readJSON(path string, out any) error {
	data, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	return json.Unmarshal(data, out)
}

func writeJSON(path string, value any) error {
	data, err := json.MarshalIndent(value, "", "  ")
	if err != nil {
		return err
	}
	return os.WriteFile(path, append(data, '\n'), 0o600)
}
