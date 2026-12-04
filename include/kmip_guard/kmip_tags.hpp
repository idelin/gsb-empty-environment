// SPDX-License-Identifier: MIT
// KMIP v2.1 TTLV tag / type / enumeration constants used by kmip_guard.
//
// The binary TTLV header carries a 3-byte big-endian Tag in the KMIP family
// (the canonical core tags are written as 0x4200xx, e.g. 0x420001).  The codec
// itself is fully tag agnostic: any 24-bit tag is preserved.  The constants
// below name the subset of the KMIP v2.1 dictionary exercised by the lifecycle
// and authorization engine.  The message-skeleton anchors (RequestMessage,
// RequestHeader, BatchCount, BatchItem, Operation, RequestPayload,
// TemplateAttribute, UniqueIdentifier) use the values published in the OASIS
// KMIP Use Cases / Specification tag tables.  The lifecycle attribute block is
// assigned inside the same 0x4200xx family for this library's embedded
// authorization profile; deployments inter-operating with a full KMIP peer
// can remap these constants at compile time if their dictionary differs.
#pragma once

#include <cstdint>

namespace kmip_guard {
namespace kmip_tag {

// ---- Message skeleton (verified KMIP tag values) -------------------------
constexpr uint32_t kRequestMessage            = 0x420001u;
constexpr uint32_t kRequestHeader             = 0x420002u;
constexpr uint32_t kResponseMessage           = 0x420003u;
constexpr uint32_t kResponseHeader            = 0x420004u;
constexpr uint32_t kProtocolVersion            = 0x420005u;
constexpr uint32_t kProtocolVersionMajor      = 0x420006u;
constexpr uint32_t kProtocolVersionMinor       = 0x420007u;
constexpr uint32_t kMaxResponseSize            = 0x420008u;
constexpr uint32_t kTimeStamp                 = 0x420009u;
constexpr uint32_t kAuthentication             = 0x42000Au;
constexpr uint32_t kCredential                = 0x42000Bu;
constexpr uint32_t kUsername                  = 0x42000Cu;
constexpr uint32_t kBatchCount                = 0x42000Du; // Integer
constexpr uint32_t kBatchOrderOption          = 0x42000Eu;
constexpr uint32_t kBatchItem                 = 0x42000Fu; // Structure (repeatable)
constexpr uint32_t kUniqueBatchItemId         = 0x420010u;
constexpr uint32_t kBatchErrorContinuation    = 0x420011u;
constexpr uint32_t kResultStatus              = 0x420012u;
constexpr uint32_t kResultReason              = 0x420013u;
constexpr uint32_t kResultMessage             = 0x420014u;
constexpr uint32_t kBatchResult               = 0x420015u; // Structure (repeatable)

// ---- Operation / payload (verified anchors) ------------------------------
constexpr uint32_t kOperation                 = 0x42005Cu; // Enumeration
constexpr uint32_t kRequestPayload            = 0x420079u; // Structure
constexpr uint32_t kTemplateAttribute         = 0x420091u; // Structure
constexpr uint32_t kUniqueIdentifier          = 0x420094u; // TextString

// ---- Object / lifecycle / authorization attributes (profile block) -------
constexpr uint32_t kName                      = 0x4200E0u; // TextString
constexpr uint32_t kObjectType                = 0x4200E1u; // Enumeration
constexpr uint32_t kState                     = 0x4200E2u; // Enumeration (State)
constexpr uint32_t kCryptographicUsageMask     = 0x4200E3u; // Enumeration bitmask
constexpr uint32_t kInitialDate               = 0x4200E4u; // DateTime
constexpr uint32_t kActivationDate            = 0x4200E5u; // DateTime
constexpr uint32_t kProcessStartDate          = 0x4200E6u; // DateTime
constexpr uint32_t kProtectStopDate           = 0x4200E7u; // DateTime
constexpr uint32_t kDeactivationDate          = 0x4200E8u; // DateTime
constexpr uint32_t kDestroyDate              = 0x4200E9u; // DateTime
constexpr uint32_t kCompromiseOccurrenceDate  = 0x4200EAu; // DateTime
constexpr uint32_t kCompromiseDate            = 0x4200EBu; // DateTime
constexpr uint32_t kRevocationReason         = 0x4200ECu; // Structure
constexpr uint32_t kRevocationReasonCode     = 0x4200EDu; // Enumeration
constexpr uint32_t kRevocationMessage         = 0x4200EEu; // TextString
constexpr uint32_t kLink                      = 0x4200EFu; // Structure (repeatable)
constexpr uint32_t kLinkType                  = 0x4200F0u; // Enumeration
constexpr uint32_t kLinkedObjectIdentifier   = 0x4200F1u; // TextString
constexpr uint32_t kCryptographicAlgorithm    = 0x4200F2u; // Enumeration
constexpr uint32_t kCryptographicLength       = 0x4200F3u; // Integer
constexpr uint32_t kKeyBlock                 = 0x4200F4u; // Structure
constexpr uint32_t kKeyValue                  = 0x4200F5u; // ByteString
constexpr uint32_t kPolicyAllowReadonly       = 0x4200F6u; // Boolean (Deactivated read-only policy)
constexpr uint32_t kNewUniqueIdentifier       = 0x4200F7u; // TextString (Re-key successor id)
constexpr uint32_t kRekeyActivateSuccessor   = 0x4200F8u; // Boolean

// ---- KMIP Item Type codes (section 9.1.1 / 10.1) ------------------------
constexpr uint8_t kTypeStructure    = 0x01;
constexpr uint8_t kTypeInteger       = 0x02; // 4 bytes, signed BE
constexpr uint8_t kTypeLongInteger  = 0x03; // 8 bytes, signed BE
constexpr uint8_t kTypeBigInteger    = 0x04; // variable, two's complement BE
constexpr uint8_t kTypeEnumeration  = 0x05; // 4 bytes, unsigned BE
constexpr uint8_t kTypeBoolean       = 0x06; // 1 semantic byte (0x00/0x01)
constexpr uint8_t kTypeTextString    = 0x07; // UTF-8
constexpr uint8_t kTypeByteString    = 0x08; // raw
constexpr uint8_t kTypeDateTime      = 0x09; // 8 bytes, POSIX seconds BE
constexpr uint8_t kTypeInterval      = 0x0A; // 4 bytes, seconds BE

// ---- KMIP Operation enumeration values used by the engine ----------------
constexpr uint32_t kOpCreate        = 0x00000001u;
constexpr uint32_t kOpRegister       = 0x00000003u;
constexpr uint32_t kOpReKey         = 0x00000004u;
constexpr uint32_t kOpActivate      = 0x00000011u; // 17
constexpr uint32_t kOpRevoke       = 0x00000012u; // 18
constexpr uint32_t kOpDestroy       = 0x00000013u; // 19
constexpr uint32_t kOpGet           = 0x0000000Au; // 10 (per OASIS use-case vector)

// ---- KMIP State enumeration (matches the task's numeric matrix) ----------
constexpr uint32_t kStatePreActive             = 1u;
constexpr uint32_t kStateActive                  = 2u;
constexpr uint32_t kStateDeactivated           = 3u;
constexpr uint32_t kStateCompromised            = 4u;
constexpr uint32_t kStateDestroyed              = 5u;
constexpr uint32_t kStateDestroyedCompromised   = 6u;

// ---- KMIP Revocation Reason enumeration -----------------------------------
constexpr uint32_t kRevokeUnspecified        = 1u;
constexpr uint32_t kRevokeKeyCompromise       = 2u;
constexpr uint32_t kRevokeCACompromise        = 3u;
constexpr uint32_t kRevokeAffiliationChanged  = 4u;
constexpr uint32_t kRevokeSuperseded          = 5u;
constexpr uint32_t kRevokeCessationOfOperation= 6u;
constexpr uint32_t kRevokePrivilegeRevoked    = 7u;

// ---- KMIP Link Type enumeration -------------------------------------------
constexpr uint32_t kLinkPrevious = 1u;
constexpr uint32_t kLinkNext     = 2u;

// ---- KMIP Object Type enumeration (subset) --------------------------------
constexpr uint32_t kObjectTypeSymmetricKey = 0x00000001u;
constexpr uint32_t kObjectTypePublicKey     = 0x00000002u;
constexpr uint32_t kObjectTypePrivateKey   = 0x00000003u;

} // namespace kmip_tag
} // namespace kmip_guard
