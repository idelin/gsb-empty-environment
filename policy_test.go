package ldapguard

import (
	"errors"
	"testing"
)

func testPolicy() *Policy {
	p := DefaultPolicy()
	p.DeniedSubtrees = []string{
		"cn=Admin,ou=Sec,dc=corp,dc=local",
		"cn=breakglass+ou=emergency,dc=corp,dc=local",
	}
	return p
}

func checkSearchBase(t *testing.T, p *Policy, base string) error {
	t.Helper()
	msg, err := ParseMessage(buildSearchMessage(base, presentFilter("objectClass")))
	if err != nil {
		t.Fatalf("ParseMessage: %v", err)
	}
	return p.CheckMessage(msg)
}

func TestBlockedSubtreeHexEscapeBypass(t *testing.T) {
	p := testPolicy()
	// Attacker rewrites cn=Admin,ou=Sec as CN=\41dmin , OU=sec.
	if err := checkSearchBase(t, p, `CN=\41dmin , OU=sec, DC=corp, DC=local`); !errors.Is(err, ErrDeniedSubtree) {
		t.Fatalf("err = %v, want ErrDeniedSubtree", err)
	}
}

func TestBlockedSubtreeDescendant(t *testing.T) {
	p := testPolicy()
	if err := checkSearchBase(t, p, "uid=root,cn=admin,ou=sec,dc=corp,dc=local"); !errors.Is(err, ErrDeniedSubtree) {
		t.Fatalf("err = %v, want ErrDeniedSubtree", err)
	}
}

func TestBlockedSubtreeMultiValuedRDNReorder(t *testing.T) {
	p := testPolicy()
	// Denied: cn=breakglass+ou=emergency. Attacker swaps AVA order and
	// mixes case/hex escapes.
	if err := checkSearchBase(t, p, `OU=\45mergency+CN=breakglass,dc=corp,dc=local`); !errors.Is(err, ErrDeniedSubtree) {
		t.Fatalf("err = %v, want ErrDeniedSubtree", err)
	}
}

func TestAllowedSubtreeOutsideDenyList(t *testing.T) {
	p := testPolicy()
	if err := checkSearchBase(t, p, "ou=people,dc=corp,dc=local"); err != nil {
		t.Fatalf("err = %v, want nil", err)
	}
	// Prefix-similar but distinct RDN value must not match.
	if err := checkSearchBase(t, p, "cn=admin2,ou=sec,dc=corp,dc=local"); err != nil {
		t.Fatalf("err = %v, want nil", err)
	}
}

func TestRejectSensitiveAttributePresentFilter(t *testing.T) {
	p := DefaultPolicy()
	// (userPassword=*) wildcard enumeration.
	msg, err := ParseMessage(buildSearchMessage("ou=people,dc=corp", presentFilter("userPassword")))
	if err != nil {
		t.Fatalf("ParseMessage: %v", err)
	}
	if err := p.CheckMessage(msg); !errors.Is(err, ErrSensitiveAttribute) {
		t.Fatalf("err = %v, want ErrSensitiveAttribute", err)
	}
}

func TestRejectSensitiveAttributeNestedInFilter(t *testing.T) {
	p := DefaultPolicy()
	filter := andFilter(
		equalityFilter("objectClass", "user"),
		orFilter(
			presentFilter("cn"),
			equalityFilter("unicodePwd", "x"),
		),
	)
	msg, err := ParseMessage(buildSearchMessage("dc=corp", filter))
	if err != nil {
		t.Fatalf("ParseMessage: %v", err)
	}
	if err := p.CheckMessage(msg); !errors.Is(err, ErrSensitiveAttribute) {
		t.Fatalf("err = %v, want ErrSensitiveAttribute", err)
	}
}

func TestRejectSensitiveAttributeInSelection(t *testing.T) {
	p := DefaultPolicy()
	msg, err := ParseMessage(buildSearchMessage("dc=corp", presentFilter("objectClass"), "cn", "sambaNTPassword"))
	if err != nil {
		t.Fatalf("ParseMessage: %v", err)
	}
	if err := p.CheckMessage(msg); !errors.Is(err, ErrSensitiveAttribute) {
		t.Fatalf("err = %v, want ErrSensitiveAttribute", err)
	}
}

func TestAllowBenignSearch(t *testing.T) {
	p := testPolicy()
	filter := andFilter(
		equalityFilter("objectClass", "person"),
		presentFilter("mail"),
	)
	msg, err := ParseMessage(buildSearchMessage("ou=people,dc=corp,dc=local", filter, "cn", "mail"))
	if err != nil {
		t.Fatalf("ParseMessage: %v", err)
	}
	if err := p.CheckMessage(msg); err != nil {
		t.Fatalf("err = %v, want nil", err)
	}
}

func TestCheckSearchInvalidBaseDN(t *testing.T) {
	p := DefaultPolicy()
	msg, err := ParseMessage(buildSearchMessage(`cn=\zz,dc=corp`, presentFilter("objectClass")))
	if err != nil {
		t.Fatalf("ParseMessage: %v", err)
	}
	if err := p.CheckMessage(msg); !errors.Is(err, ErrInvalidDN) {
		t.Fatalf("err = %v, want ErrInvalidDN", err)
	}
}
