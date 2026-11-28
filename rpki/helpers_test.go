package rpki

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/rsa"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/asn1"
	"math/big"
	"net"
	"time"
)

func rsaKey() *rsa.PrivateKey {
	key, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		panic(err)
	}
	return key
}

func ecKey() *ecdsa.PrivateKey {
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		panic(err)
	}
	return key
}

// createCA builds a self-signed RPKI-style CA certificate carrying the given
// RFC 3779 ipAddrBlocks extension value.
func createCA(key crypto.Signer, ipExt []byte, serial int64) *x509.Certificate {
	template := &x509.Certificate{
		SerialNumber:          big.NewInt(serial),
		Subject:               pkix.Name{CommonName: "Test RPKI CA"},
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().Add(24 * time.Hour),
		BasicConstraintsValid: true,
		IsCA:                  true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign,
		ExtraExtensions: []pkix.Extension{{
			Id:       oidExtPEIPAddrBlocks,
			Critical: true,
			Value:    ipExt,
		}},
	}
	der, err := x509.CreateCertificate(rand.Reader, template, template, key.Public(), key)
	if err != nil {
		panic(err)
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil {
		panic(err)
	}
	return cert
}

// createEE builds an EE certificate signed by parent with RFC 3779 blocks.
func createEE(eeKey crypto.Signer, parent *x509.Certificate, parentKey crypto.Signer, ipExt []byte, serial int64) *x509.Certificate {
	template := &x509.Certificate{
		SerialNumber:          big.NewInt(serial),
		Subject:               pkix.Name{CommonName: "Test RPKI EE"},
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().Add(24 * time.Hour),
		BasicConstraintsValid: true,
		IsCA:                  false,
		KeyUsage:              x509.KeyUsageDigitalSignature,
		ExtraExtensions: []pkix.Extension{{
			Id:       oidExtPEIPAddrBlocks,
			Critical: true,
			Value:    ipExt,
		}},
	}
	der, err := x509.CreateCertificate(rand.Reader, template, parent, eeKey.Public(), parentKey)
	if err != nil {
		panic(err)
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil {
		panic(err)
	}
	return cert
}

// buildIPAddrBlocksExtension constructs the OCTET STRING content of an
// id-pe-ipAddrBlocks extension from CIDR strings.
func buildIPAddrBlocksExtension(prefixes ...string) []byte {
	families := make(map[uint16][]asn1.BitString)
	for _, cidr := range prefixes {
		ip, network, err := net.ParseCIDR(cidr)
		if err != nil {
			panic(err)
		}
		ones, _ := network.Mask.Size()
		var afi uint16
		if ip.To4() != nil {
			afi = AFIIPv4
		} else {
			afi = AFIIPv6
		}
		families[afi] = append(families[afi], prefixBitString(network.IP, ones))
	}

	var seq []ipAddrFamily
	for _, afi := range []uint16{AFIIPv4, AFIIPv6} {
		list, ok := families[afi]
		if !ok {
			continue
		}
		entries := make([]asn1.RawValue, 0, len(list))
		for _, bs := range list {
			bsDER, err := asn1.Marshal(bs)
			if err != nil {
				panic(err)
			}
			var bsRaw asn1.RawValue
			if _, err := asn1.Unmarshal(bsDER, &bsRaw); err != nil {
				panic(err)
			}
			entryBytes, err := asn1.Marshal(ipAddress{Address: bsRaw})
			if err != nil {
				panic(err)
			}
			entries = append(entries, asn1.RawValue{
				Class:      2,
				Tag:        0,
				IsCompound: true,
				Bytes:      entryBytes,
			})
		}
		choiceContent, err := asn1.Marshal(entries)
		if err != nil {
			panic(err)
		}
		seq = append(seq, ipAddrFamily{
			AddressFamily: []byte{0x00, byte(afi)},
			IPAddressChoice: asn1.RawValue{
				Class:      2,
				Tag:        0,
				IsCompound: true,
				Bytes:      choiceContent,
			},
		})
	}
	out, err := asn1.Marshal(seq)
	if err != nil {
		panic(err)
	}
	return out
}

func prefixBitString(ip net.IP, ones int) asn1.BitString {
	if v4 := ip.To4(); v4 != nil {
		ip = v4
	}
	needed := (ones + 7) / 8
	body := make([]byte, needed)
	copy(body, ip[:needed])
	// Zero the unused trailing bits so the BIT STRING is canonical DER.
	if rem := ones % 8; rem != 0 && needed > 0 {
		body[needed-1] &= byte(0xFF << (8 - rem))
	}
	return asn1.BitString{Bytes: body, BitLength: ones}
}
