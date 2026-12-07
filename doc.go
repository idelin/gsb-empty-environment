// Package skverify parses and verifies OpenSSH hardware-security-key
// (SK) public keys and user-authentication signatures for the
// sk-ssh-ed25519@openssh.com and sk-ecdsa-sha2-nistp256@openssh.com
// key types, as specified by OpenSSH PROTOCOL.u2f.
//
// # Wire formats
//
// All SSH wire strings are encoded as a big-endian uint32 length followed
// by the raw bytes.
//
// Public key blob (the SSH public key encoding carried in
// SSH_MSG_USERAUTH_REQUEST and in authorized_keys lines):
//
//	sk-ssh-ed25519@openssh.com:
//	    string key type
//	    string raw 32-byte Ed25519 public key
//	    string application
//
//	sk-ecdsa-sha2-nistp256@openssh.com:
//	    string key type
//	    string curve name ("nistp256")
//	    string uncompressed P-256 point (0x04 || X || Y, 65 bytes)
//	    string application
//
// Signature frame (the SK signature blob carried as the userauth
// signature field):
//
//	string key type
//	string inner signature
//	byte  authenticator flags (UP = 0x01, UV = 0x04)
//	uint32 big-endian signature counter
//
// The inner signature is a raw 64-byte Ed25519 signature for the
// Ed25519 SK type, and an SSH-encoded ECDSA signature
// ("ecdsa-sha2-nistp256" || mpint r || mpint s) for the ECDSA SK type.
//
// # Signed challenge data
//
// The hardware key signs the following 69-byte authenticator data:
//
//	SHA256(application) || flags || uint32-be(counter) || SHA256(message)
//
// Ed25519 verifies this buffer directly with crypto/ed25519; P-256
// verifies SHA256 of this buffer with crypto/ecdsa.
//
// # Policy
//
// Policy adds the bastion-server policy layer on top of the pure
// codec/crypto primitives: the application must match the configured
// whitelist exactly, the UP flag is always required, UV is required
// when Policy.RequireUV is set, and each key's persisted counter must
// be strictly greater than the counter previously observed for that
// key. MemoryCounterStore and FileCounterStore provide counter
// persistence; custom stores may implement CounterStore.
//
// Every parser rejects truncated frames and trailing bytes, so a frame
// that is cut short or carries extra data fails closed.
package skverify
