export {
  decodeCbor,
  decodeCborItem,
  encodeCbor,
  concatBytes,
  cborEqual,
  isCborMap,
  CborMap,
  type CborValue,
  type CborEncodable,
} from "./cbor.ts";
export {
  decodeCosePublicKey,
  verifyCoseSignature,
  DEFAULT_ALGORITHM_WHITELIST,
  COSE_ALG_ES256,
  COSE_ALG_EDDSA,
  COSE_ALG_RS256,
  type CosePublicKey,
} from "./cose.ts";
export {
  parseAuthenticatorData,
  expectedRpIdHash,
  FLAG_UP,
  FLAG_UV,
  FLAG_BE,
  FLAG_BS,
  FLAG_AT,
  FLAG_ED,
  type ParsedAuthenticatorData,
  type AttestedCredentialData,
} from "./authenticatorData.ts";
export {
  parseClientDataJSON,
  CLIENT_DATA_CREATE,
  CLIENT_DATA_GET,
  type ParsedClientData,
} from "./clientData.ts";
export {
  InMemoryChallengeStore,
  type ChallengeStore,
} from "./challengeStore.ts";
export {
  parsePackedStatement,
  assertAaguidExtension,
  certificatePublicKey,
  AAGUID_EXTENSION_OID_DER,
} from "./attestation.ts";
export {
  ErrorCode,
  WebAuthnEngineError,
  CborDecodeError,
  CoseDecodeError,
  AuthenticatorDataError,
  ClientDataError,
  OriginError,
  PolicyError,
  AttestationError,
  SignatureVerificationError,
  CloneDetectedError,
  CredentialFrozenError,
  type ErrorCodeValue,
} from "./errors.ts";
export {
  WebAuthnVerifier,
  type OriginPolicy,
  type RelyingPartyOptions,
  type RegistrationInput,
  type AuthenticationInput,
  type StoredCredential,
  type AuthenticationResult,
} from "./webauthn.ts";
