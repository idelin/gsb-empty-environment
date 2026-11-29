package ikev2

// HeaderLen is the fixed size of an IKEv2 message header (RFC 7296 3.1).
const HeaderLen = 28

// GenericPayloadHeaderLen is the 4-byte generic payload header (RFC 7296 3.2).
const GenericPayloadHeaderLen = 4

// Version value: high nibble major version 2, low nibble minor version 0.
const Version = 0x20

// Header flag bits (RFC 7296 3.1).
const (
	FlagInitiator byte = 0x08
	FlagVersion   byte = 0x10
	FlagResponse  byte = 0x20
)

// Exchange types (RFC 7296 1.2).
const (
	ExchangeIKE_SA_INIT     byte = 34
	ExchangeIKE_AUTH        byte = 35
	ExchangeCREATE_CHILD_SA byte = 36
	ExchangeINFORMATIONAL   byte = 37
)

// Payload types (RFC 7296 3.2).
const (
	PayloadNone        byte = 0
	PayloadSA          byte = 33
	PayloadKE          byte = 34
	PayloadIDi         byte = 35
	PayloadIDr         byte = 36
	PayloadCERT        byte = 37
	PayloadCERTREQ     byte = 38
	PayloadAUTH        byte = 39
	PayloadNonce       byte = 40
	PayloadNotify      byte = 41
	PayloadDelete      byte = 42
	PayloadVendorID    byte = 43
	PayloadTSi         byte = 44
	PayloadTSr         byte = 45
	PayloadSk          byte = 46
	PayloadCP          byte = 47
	PayloadEAP         byte = 48
	PayloadGSPM        byte = 49
	PayloadIKEFragment byte = 51
)

// Generic payload critical flag (bit 7 of the flags byte).
const PayloadCritical byte = 0x80

// Notify types relevant to this package.
const (
	NotifyCOOKIE       uint16 = 16390
	NotifyNoProposal   uint16 = 14
	NotifyInvalidKE    uint16 = 17
	NotifyInvalidMajor uint16 = 5
)

// Transform types (RFC 7296 3.3.2).
const (
	TransformEncryption byte = 1
	TransformPRF        byte = 2
	TransformInteg      byte = 3
	TransformDH         byte = 4
	TransformESN        byte = 5
)

// Encryption transform IDs (ENCR).
const (
	ENCR_DES                uint16 = 1 // block 8-byte, broken
	ENCR_3DES               uint16 = 3 // weak
	ENCR_CAST               uint16 = 6
	ENCR_BLOWFISH           uint16 = 7
	ENCR_NULL               uint16 = 11 // no confidentiality
	ENCR_AES_CBC            uint16 = 12
	ENCR_AES_CTR            uint16 = 13
	ENCR_AES_CCM_ICV8       uint16 = 14 // combined mode
	ENCR_AES_CCM_ICV12      uint16 = 15
	ENCR_AES_CCM_ICV16      uint16 = 16
	ENCR_AES_GCM_ICV8       uint16 = 18
	ENCR_AES_GCM_ICV12      uint16 = 19
	ENCR_AES_GCM_ICV16      uint16 = 20
	ENCR_NULL_AUTH_AES_GMAC uint16 = 21
	ENCR_CAMELLIA_CBC       uint16 = 23
	ENCR_CAMELLIA_CTR       uint16 = 24
	ENCR_CHACHA20_POLY1305  uint16 = 28
)

// Pseudo-random function transform IDs (PRF).
const (
	PRF_HMAC_MD5         uint16 = 1
	PRF_HMAC_SHA1        uint16 = 2
	PRF_HMAC_AES128_XCBC uint16 = 3
	PRF_HMAC_SHA2_256    uint16 = 5
	PRF_HMAC_SHA2_384    uint16 = 6
	PRF_HMAC_SHA2_512    uint16 = 7
	PRF_AES128_CMAC      uint16 = 8
)

// Integrity transform IDs (INTEG).
const (
	INTEG_NONE              uint16 = 0
	INTEG_HMAC_MD5_96       uint16 = 1
	INTEG_HMAC_SHA1_96      uint16 = 2
	INTEG_AES_XCBC_96       uint16 = 3
	INTEG_HMAC_SHA2_256_128 uint16 = 12
	INTEG_HMAC_SHA2_384_192 uint16 = 13
	INTEG_HMAC_SHA2_512_256 uint16 = 14
	INTEG_AES_CMAC_96       uint16 = 15
	INTEG_HMAC_AES_128_GMAC uint16 = 19
	INTEG_HMAC_AES_192_GMAC uint16 = 20
	INTEG_HMAC_AES_256_GMAC uint16 = 21
)

// Diffie-Hellman group transform IDs.
const (
	DH_NONE        uint16 = 0
	DH_MODP_768    uint16 = 1
	DH_MODP_1024   uint16 = 2
	DH_MODP_1536   uint16 = 5
	DH_MODP_2048   uint16 = 14
	DH_MODP_3072   uint16 = 15
	DH_MODP_4096   uint16 = 16
	DH_MODP_6144   uint16 = 17
	DH_MODP_8192   uint16 = 18
	DH_ECP_256     uint16 = 19
	DH_ECP_384     uint16 = 20
	DH_ECP_521     uint16 = 21
	DH_ECP_256_BP  uint16 = 27
	DH_ECP_384_BP  uint16 = 28
	DH_ECP_512_BP  uint16 = 29
	DH_CURVE_25519 uint16 = 31
	DH_CURVE_448   uint16 = 32
)

// Extended Sequence Numbers transform values.
const (
	ESNNoESN       uint16 = 0
	ESNExtendedESN uint16 = 1
	ESNNoESNOnly   uint16 = 2
)

// Protocol IDs used inside proposals.
const (
	ProtocolIKE uint8 = 1
	ProtocolAH  uint8 = 2
	ProtocolESP uint8 = 3
)

// notifyCookieNonceLen is the random nonce embedded in each issued cookie.
const notifyCookieNonceLen = 16
