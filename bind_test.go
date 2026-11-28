package ldapguard

import (
	"errors"
	"testing"
)

func parseBind(t *testing.T, data []byte) *BindRequest {
	t.Helper()
	msg, err := ParseMessage(data)
	if err != nil {
		t.Fatalf("ParseMessage: %v", err)
	}
	bind, ok := msg.Op.(*BindRequest)
	if !ok {
		t.Fatalf("Op type = %T, want *BindRequest", msg.Op)
	}
	return bind
}

func TestParseSimpleBind(t *testing.T) {
	bind := parseBind(t, buildBindMessage(1, 3, "uid=alice,ou=people,dc=example,dc=com", simpleAuth("pw")))
	if bind.AuthChoice != AuthSimple {
		t.Fatalf("AuthChoice = %d, want AuthSimple", bind.AuthChoice)
	}
	if bind.Name != "uid=alice,ou=people,dc=example,dc=com" || string(bind.Password) != "pw" {
		t.Fatalf("unexpected bind: %+v", bind)
	}
}

func TestParseSASLBind(t *testing.T) {
	bind := parseBind(t, buildBindMessage(1, 3, "", saslAuth("GSSAPI", []byte{0xde, 0xad})))
	if bind.AuthChoice != AuthSASL {
		t.Fatalf("AuthChoice = %d, want AuthSASL", bind.AuthChoice)
	}
	if bind.SASLMechanism != "GSSAPI" || string(bind.SASLCredentials) != "\xde\xad" {
		t.Fatalf("unexpected SASL bind: %+v", bind)
	}
}

func TestRejectLDAPv2Downgrade(t *testing.T) {
	bind := parseBind(t, buildBindMessage(1, 2, "cn=admin", simpleAuth("pw")))
	p := DefaultPolicy()
	p.TLSActive = true
	if err := p.CheckBind(bind); !errors.Is(err, ErrVersionDowngrade) {
		t.Fatalf("err = %v, want ErrVersionDowngrade", err)
	}
}

func TestRejectAnonymousBind(t *testing.T) {
	bind := parseBind(t, buildBindMessage(1, 3, "", simpleAuth("")))
	if !bind.IsAnonymous() {
		t.Fatal("IsAnonymous = false, want true")
	}
	if err := DefaultPolicy().CheckBind(bind); !errors.Is(err, ErrAnonymousBind) {
		t.Fatalf("err = %v, want ErrAnonymousBind", err)
	}
}

func TestRejectUnauthenticatedBind(t *testing.T) {
	// Classic RFC 4513 bypass: non-empty DN with empty password.
	bind := parseBind(t, buildBindMessage(1, 3, "cn=admin,dc=example,dc=com", simpleAuth("")))
	if !bind.IsUnauthenticated() {
		t.Fatal("IsUnauthenticated = false, want true")
	}
	p := DefaultPolicy()
	p.TLSActive = true // TLS must not rescue an empty password.
	if err := p.CheckBind(bind); !errors.Is(err, ErrUnauthenticatedBind) {
		t.Fatalf("err = %v, want ErrUnauthenticatedBind", err)
	}
}

func TestRejectCleartextSimpleBindWithoutTLS(t *testing.T) {
	bind := parseBind(t, buildBindMessage(1, 3, "cn=admin", simpleAuth("pw")))
	p := DefaultPolicy() // RequireStrongAuth, TLSActive=false
	if err := p.CheckBind(bind); !errors.Is(err, ErrWeakAuthentication) {
		t.Fatalf("err = %v, want ErrWeakAuthentication", err)
	}
}

func TestAllowSimpleBindOverTLS(t *testing.T) {
	bind := parseBind(t, buildBindMessage(1, 3, "cn=admin", simpleAuth("pw")))
	p := DefaultPolicy()
	p.TLSActive = true
	if err := p.CheckBind(bind); err != nil {
		t.Fatalf("err = %v, want nil", err)
	}
}

func TestRejectWeakSASLMechanisms(t *testing.T) {
	p := DefaultPolicy()
	for _, mech := range []string{"PLAIN", "ANONYMOUS", "LOGIN", "CRAM-MD5"} {
		t.Run(mech, func(t *testing.T) {
			bind := parseBind(t, buildBindMessage(1, 3, "", saslAuth(mech, []byte("x"))))
			err := p.CheckBind(bind)
			if mech == "ANONYMOUS" {
				if !errors.Is(err, ErrAnonymousBind) {
					t.Fatalf("err = %v, want ErrAnonymousBind", err)
				}
				return
			}
			if !errors.Is(err, ErrWeakAuthentication) {
				t.Fatalf("err = %v, want ErrWeakAuthentication", err)
			}
		})
	}
}

func TestAllowWhitelistedSASLMechanisms(t *testing.T) {
	p := DefaultPolicy()
	for _, mech := range []string{"GSSAPI", "EXTERNAL", "gss-spnego"} {
		t.Run(mech, func(t *testing.T) {
			bind := parseBind(t, buildBindMessage(1, 3, "", saslAuth(mech, nil)))
			if err := p.CheckBind(bind); err != nil {
				t.Fatalf("err = %v, want nil", err)
			}
		})
	}
}

func TestRejectSASLPlainEvenWhenWhitelistedWithoutTLS(t *testing.T) {
	// PLAIN explicitly whitelisted but connection is not TLS-protected.
	p := DefaultPolicy()
	p.AllowedSASLMechanisms = append(p.AllowedSASLMechanisms, "PLAIN")
	bind := parseBind(t, buildBindMessage(1, 3, "", saslAuth("PLAIN", []byte("\x00user\x00pw"))))
	if err := p.CheckBind(bind); !errors.Is(err, ErrWeakAuthentication) {
		t.Fatalf("err = %v, want ErrWeakAuthentication", err)
	}
}

func TestCheckMessageDispatchesBind(t *testing.T) {
	msg, err := ParseMessage(buildBindMessage(1, 3, "cn=admin", simpleAuth("")))
	if err != nil {
		t.Fatalf("ParseMessage: %v", err)
	}
	if err := DefaultPolicy().CheckMessage(msg); !errors.Is(err, ErrUnauthenticatedBind) {
		t.Fatalf("err = %v, want ErrUnauthenticatedBind", err)
	}
}
