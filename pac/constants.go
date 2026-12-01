package pac

// PAC_INFO_BUFFER ulType values ([MS-PAC] 2.4.1).
const (
	// TypeLogonInfo is the KERB_VALIDATION_INFO buffer (LOGON_INFO, 1).
	TypeLogonInfo uint32 = 1
	// TypeServerChecksum is the PAC_SIGNATURE_DATA produced with the service key (6).
	TypeServerChecksum uint32 = 6
	// TypePrivSvrChecksum is the KDC/krbtgt PAC_SIGNATURE_DATA (7).
	TypePrivSvrChecksum uint32 = 7
	// TypeClientInfo is PAC_CLIENT_INFO (ClientId FILETIME + UTF-16LE cname) (10).
	TypeClientInfo uint32 = 10
	// TypeAttributesInfo is PAC_ATTRIBUTES_INFO (16).
	TypeAttributesInfo uint32 = 16
	// TypeRequestorSID is the binary requestor Windows SID (17).
	TypeRequestorSID uint32 = 17
)

// PAC_SIGNATURE_DATA SignatureType values ([MS-PAC] 2.8, [MS-KILE] 2.2.12).
const (
	// SigTypeHMACMD5RC4 is KERB_CHECKSUM_HMAC_MD5 (0xFFFFFF76 == -138), 16-byte tag.
	SigTypeHMACMD5RC4 uint32 = 0xFFFFFF76
	// SigTypeHMACSHA196AES128 is KERB_CHECKSUM_HMAC_SHA1_96_AES128 (0x8003), 12-byte tag.
	SigTypeHMACSHA196AES128 uint32 = 0x00008003
	// SigTypeHMACSHA196AES256 is KERB_CHECKSUM_HMAC_SHA1_96_AES256 (0x8004), 12-byte tag.
	SigTypeHMACSHA196AES256 uint32 = 0x00008004
)

// Kerberos key usage numbers ([MS-KILE] 3.1.5.9, RFC 4120 7.5.1).
const (
	// KeyUsageNonKerbSalt is KERB_NON_KERB_SALT (16).
	KeyUsageNonKerbSalt uint32 = 16
	// KeyUsageNonKerbCksumSalt is KERB_NON_KERB_CKSUM_SALT (17), mandated for PAC signatures.
	KeyUsageNonKerbCksumSalt uint32 = 17
)

const (
	pactypeVersion0 = 0
	pactypeHeader   = 8
	infoBufferSize  = 16
	sigTagSize96    = 12 // HMAC-SHA1-96 truncation length in octets
	sigTagSizeMD5   = 16
)

// UserFlags bits in KERB_VALIDATION_INFO ([MS-PAC] 2.5.2).
const (
	UserFlagLogonExtraSids   uint32 = 0x00000020 // LOGON_EXTRA_SIDS
	UserFlagLogonResourceGrp uint32 = 0x00000200 // LOGON_RESOURCE_GROUPS
)

// privilegedRIDs are well-known administrative relative identifiers that must
// never be accepted through the auxiliary ExtraSids / ResourceGroupIds lists
// of a cross-domain PAC without an explicit, policy-widened trust decision.
var privilegedRIDs = map[uint32]struct{}{
	500: {}, // Administrator (domain built-in account)
	502: {}, // KRBTGT
	512: {}, // Domain Admins
	516: {}, // Domain Controllers
	518: {}, // Schema Admins
	519: {}, // Enterprise Admins (forest root)
	520: {}, // Group Policy Creator Owners
	521: {}, // Read-only Domain Controllers
	544: {}, // BUILTIN\Administrators
	548: {}, // Account Operators
	549: {}, // Server Operators
	550: {}, // Print Operators
	551: {}, // Backup Operators
	552: {}, // Replicator
}
