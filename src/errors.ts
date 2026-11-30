/**
 * Stable error codes emitted by the verification engine.
 */
export const ErrorCode = {
  CborDecodeError: "CBOR_DECODE_ERROR",
  CoseDecodeError: "COSE_DECODE_ERROR",
  AuthenticatorDataError: "AUTHENTICATOR_DATA_ERROR",
  ClientDataError: "CLIENT_DATA_ERROR",
  ChallengeNotFound: "CHALLENGE_NOT_FOUND",
  ChallengeExpired: "CHALLENGE_EXPIRED",
  OriginRejected: "ORIGIN_REJECTED",
  CrossOriginRejected: "CROSS_ORIGIN_REJECTED",
  TopOriginRejected: "TOP_ORIGIN_REJECTED",
  RpIdHashMismatch: "RP_ID_HASH_MISMATCH",
  FlagsPolicyViolation: "FLAGS_POLICY_VIOLATION",
  UserVerificationRequired: "UV_REQUIRED",
  AlgorithmRejected: "ALGORITHM_REJECTED",
  AttestationRejected: "ATTESTATION_REJECTED",
  SignatureInvalid: "SIGNATURE_INVALID",
  TypeMismatch: "TYPE_MISMATCH",
  CloneDetected: "CLONE_DETECTED",
  CredentialFrozen: "CREDENTIAL_FROZEN",
} as const;

export type ErrorCodeValue = (typeof ErrorCode)[keyof typeof ErrorCode];

export class WebAuthnEngineError extends Error {
  readonly code: ErrorCodeValue;

  constructor(code: ErrorCodeValue, message: string, options?: { cause?: unknown }) {
    super(message, options);
    this.name = new.target.name;
    this.code = code;
  }
}

export class CborDecodeError extends WebAuthnEngineError {
  constructor(message: string, options?: { cause?: unknown }) {
    super(ErrorCode.CborDecodeError, message, options);
  }
}

export class CoseDecodeError extends WebAuthnEngineError {
  constructor(message: string, options?: { cause?: unknown }) {
    super(ErrorCode.CoseDecodeError, message, options);
  }
}

export class AuthenticatorDataError extends WebAuthnEngineError {
  constructor(message: string, options?: { cause?: unknown }) {
    super(ErrorCode.AuthenticatorDataError, message, options);
  }
}

export class ClientDataError extends WebAuthnEngineError {
  constructor(message: string, options?: { cause?: unknown }) {
    super(ErrorCode.ClientDataError, message, options);
  }
}

export class OriginError extends WebAuthnEngineError {
  constructor(code: ErrorCodeValue, message: string) {
    super(code, message);
  }
}

export class PolicyError extends WebAuthnEngineError {
  constructor(code: ErrorCodeValue, message: string) {
    super(code, message);
  }
}

export class AttestationError extends WebAuthnEngineError {
  constructor(message: string, options?: { cause?: unknown }) {
    super(ErrorCode.AttestationRejected, message, options);
  }
}

export class SignatureVerificationError extends WebAuthnEngineError {
  constructor(message: string, options?: { cause?: unknown }) {
    super(ErrorCode.SignatureInvalid, message, options);
  }
}

import type { StoredCredential } from "./webauthn.ts";

export class CloneDetectedError extends WebAuthnEngineError {
  readonly frozenCredential?: StoredCredential;

  constructor(message: string, frozenCredential?: StoredCredential) {
    super(ErrorCode.CloneDetected, message);
    if (frozenCredential !== undefined) {
      this.frozenCredential = frozenCredential;
    }
  }
}

export class CredentialFrozenError extends WebAuthnEngineError {
  constructor(message: string) {
    super(ErrorCode.CredentialFrozen, message);
  }
}
