package ocspverify

// RFC 6960 and PKIX OIDs used by this package.
var (
	OIDOCSPBasic       = OID{1, 3, 6, 1, 5, 5, 7, 48, 1, 1}
	OIDOCSPNonce       = OID{1, 3, 6, 1, 5, 5, 7, 48, 1, 2}
	OIDEKUOCSPSigning  = OID{1, 3, 6, 1, 5, 5, 7, 3, 9}
	OIDSHA1            = OID{1, 3, 14, 3, 2, 26}
	OIDSHA256          = OID{2, 16, 840, 1, 101, 3, 4, 2, 1}
	OIDSHA384          = OID{2, 16, 840, 1, 101, 3, 4, 2, 2}
	OIDSHA512          = OID{2, 16, 840, 1, 101, 3, 4, 2, 3}
	OIDRSAEncryption   = OID{1, 2, 840, 113549, 1, 1, 1}
	OIDSHA1WithRSA     = OID{1, 2, 840, 113549, 1, 1, 5}
	OIDSHA256WithRSA   = OID{1, 2, 840, 113549, 1, 1, 11}
	OIDSHA384WithRSA   = OID{1, 2, 840, 113549, 1, 1, 12}
	OIDSHA512WithRSA   = OID{1, 2, 840, 113549, 1, 1, 13}
	OIDRSAPSS          = OID{1, 2, 840, 113549, 1, 1, 10}
	OIDECDSAWithSHA1   = OID{1, 2, 840, 10045, 4, 1}
	OIDECDSAWithSHA256 = OID{1, 2, 840, 10045, 4, 3, 2}
	OIDECDSAWithSHA384 = OID{1, 2, 840, 10045, 4, 3, 3}
	OIDECDSAWithSHA512 = OID{1, 2, 840, 10045, 4, 3, 4}
	OIDEd25519         = OID{1, 3, 101, 112}
)
