import { createHash, timingSafeEqual, type KeyObject } from "node:crypto";
import {
  parseAuthenticatorData,
  expectedRpIdHash,
  type ParsedAuthenticatorData,
} from "./authenticatorData.ts";
import {
  CLIENT_DATA_CREATE,
  CLIENT_DATA_GET,
  parseClientDataJSON,
  type ParsedClientData,
} from "./clientData.ts";
import { decodeCbor, isCborMap, CborMap, concatBytes } from "./cbor.ts";
import {
  DEFAULT_ALGORITHM_WHITELIST,
  decodeCosePublicKey,
  verifyCoseSignature,
  type CosePublicKey,
} from "./cose.ts";
import type { ChallengeStore } from "./challengeStore.ts";
import {
  assertAaguidExtension,
  certificatePublicKey,
  parsePackedStatement,
} from "./attestation.ts";
import {
  AttestationError,
  AuthenticatorDataError,
  ClientDataError,
  CloneDetectedError,
  CredentialFrozenError,
  OriginError,
  PolicyError,
  ErrorCode,
} from "./errors.ts";

export interface OriginPolicy {
  /** Origins allowed for ordinary (same-origin) ceremonies. */
  readonly allowedOrigins: readonly string[];
  /**
   * Allowed (topOrigin, embeddedOrigin) bindings for cross-origin iframe
   * ceremonies. Empty means cross-origin ceremonies are rejected.
   */
  readonly crossOriginAllowlist?: ReadonlyArray<{
    readonly topOrigin: string;
    readonly origin: string;
  }>;
}

export interface RelyingPartyOptions {
  readonly rpId: string;
  readonly originPolicy: OriginPolicy;
  readonly challengeStore: ChallengeStore;
  readonly challengeTtlMs: number;
  readonly algorithmWhitelist?: readonly number[];
  /** Require the UV flag / user-verified ceremonies. Defaults to true. */
  readonly requireUserVerification?: boolean;
}

export interface RegistrationInput {
  readonly credentialId: Uint8Array;
  readonly clientDataJSON: Uint8Array;
  readonly attestationObject: Uint8Array;
  /** Authenticator data copied from the credential response, if available. */
  readonly authenticatorData?: Uint8Array;
}

export interface StoredCredential {
  readonly credentialId: Uint8Array;
  readonly cosePublicKey: Uint8Array;
  readonly publicKey: KeyObject;
  readonly alg: number;
  readonly signCount: number;
  readonly backupEligible: boolean;
  readonly backupState: boolean;
  readonly userVerified: boolean;
  readonly frozen: boolean;
}

export interface AuthenticationInput {
  readonly credentialId: Uint8Array;
  readonly clientDataJSON: Uint8Array;
  readonly authenticatorData: Uint8Array;
  readonly signature: Uint8Array;
  readonly storedCredential: StoredCredential;
}

export interface AuthenticationResult {
  readonly signCount: number;
  readonly backupEligible: boolean;
  readonly backupState: boolean;
  readonly userVerified: boolean;
  readonly credential: StoredCredential;
}

interface AttestationObject {
  readonly format: string;
  readonly statement: CborMap;
  readonly authenticatorData: Uint8Array;
}

export class WebAuthnVerifier {
  readonly #rpId: string;
  readonly #originPolicy: OriginPolicy;
  readonly #challengeStore: ChallengeStore;
  readonly #challengeTtlMs: number;
  readonly #algorithmWhitelist: readonly number[];
  readonly #requireUserVerification: boolean;
  readonly #expectedRpIdHash: Uint8Array;

  constructor(options: RelyingPartyOptions) {
    this.#rpId = options.rpId;
    this.#originPolicy = options.originPolicy;
    this.#challengeStore = options.challengeStore;
    this.#challengeTtlMs = options.challengeTtlMs;
    this.#algorithmWhitelist =
      options.algorithmWhitelist ?? DEFAULT_ALGORITHM_WHITELIST;
    this.#requireUserVerification = options.requireUserVerification ?? true;
    this.#expectedRpIdHash = expectedRpIdHash(options.rpId);
  }

  verifyRegistration(
    input: RegistrationInput,
    now: number = Date.now(),
  ): StoredCredential {
    const clientData = this.#parseAndCheckClientData(
      input.clientDataJSON,
      CLIENT_DATA_CREATE,
      now,
    );
    const attestationObject = this.#parseAttestationObject(input.attestationObject);
    const authData = parseAuthenticatorData(attestationObject.authenticatorData);

    if (
      input.authenticatorData !== undefined &&
      !constantTimeEqual(input.authenticatorData, authData.raw)
    ) {
      throw new AuthenticatorDataError(
        "response authenticatorData does not match attestationObject authData",
      );
    }

    this.#assertRpIdHash(authData);
    this.#assertCeremonyFlags(authData);

    if (!authData.at || authData.attestedCredentialData === null) {
      throw new AuthenticatorDataError(
        "registration authenticatorData must include attested credential data (AT=1)",
      );
    }
    const attested = authData.attestedCredentialData;
    if (!constantTimeEqual(attested.credentialId, input.credentialId)) {
      throw new PolicyError(
        ErrorCode.TypeMismatch,
        "credential ID does not match attested credential data",
      );
    }

    const cosePublicKey = decodeCosePublicKey(
      attested.credentialPublicKey,
      this.#algorithmWhitelist,
    );

    this.#verifyAttestationStatement(
      attestationObject,
      authData,
      clientData,
      cosePublicKey,
      attested.aaguid,
      now,
    );

    return Object.freeze({
      credentialId: input.credentialId,
      cosePublicKey: attested.credentialPublicKey,
      publicKey: cosePublicKey.key,
      alg: cosePublicKey.alg,
      signCount: authData.signCount,
      backupEligible: authData.be,
      backupState: authData.bs,
      userVerified: authData.uv,
      frozen: false,
    });
  }

  verifyAuthentication(
    input: AuthenticationInput,
    now: number = Date.now(),
  ): AuthenticationResult {
    const stored = input.storedCredential;
    if (stored.frozen) {
      throw new CredentialFrozenError(
        "credential is frozen due to a prior clone detection event",
      );
    }

    const clientData = this.#parseAndCheckClientData(
      input.clientDataJSON,
      CLIENT_DATA_GET,
      now,
    );
    const authData = parseAuthenticatorData(input.authenticatorData);

    this.#assertRpIdHash(authData);
    this.#assertCeremonyFlags(authData);

    if (authData.at || authData.attestedCredentialData !== null) {
      throw new AuthenticatorDataError(
        "assertion authenticatorData must not contain attested credential data",
      );
    }
    if (!constantTimeEqual(input.credentialId, stored.credentialId)) {
      throw new PolicyError(
        ErrorCode.TypeMismatch,
        "credential ID does not match stored credential",
      );
    }

    // BE is an immutable property of the credential set at registration.
    if (authData.be !== stored.backupEligible) {
      throw new PolicyError(
        ErrorCode.FlagsPolicyViolation,
        "backup eligibility (BE) changed after registration; credential binding is invalid",
      );
    }

    const cosePublicKey: CosePublicKey = Object.freeze({
      alg: stored.alg,
      key: stored.publicKey,
      coseKey: new CborMap([]),
    });
    const signedData = concatBytes([
      authData.raw,
      createHash("sha256").update(clientData.raw).digest(),
    ]);
    verifyCoseSignature(cosePublicKey, signedData, input.signature);

    const newSignCount = authData.signCount;
    const counterWasObserved = stored.signCount > 0 || newSignCount > 0;
    if (
      stored.backupEligible === false &&
      counterWasObserved &&
      newSignCount <= stored.signCount
    ) {
      const frozenCredential = freezeCredential(stored, authData);
      throw new CloneDetectedError(
        `signCount regression detected (stored=${stored.signCount}, new=${newSignCount}); credential frozen`,
        frozenCredential,
      );
    }

    const credential = Object.freeze({
      ...stored,
      signCount: newSignCount,
      backupState: authData.bs,
      userVerified: authData.uv,
    });

    return Object.freeze({
      signCount: newSignCount,
      backupEligible: authData.be,
      backupState: authData.bs,
      userVerified: authData.uv,
      credential,
    });
  }

  #parseAndCheckClientData(
    rawClientData: Uint8Array,
    expectedType: string,
    now: number,
  ): ParsedClientData {
    let clientData: ParsedClientData;
    try {
      clientData = parseClientDataJSON(rawClientData);
    } catch (error) {
      if (error instanceof ClientDataError) {
        throw error;
      }
      throw new ClientDataError("failed to parse clientDataJSON", { cause: error });
    }

    if (clientData.type !== expectedType) {
      throw new PolicyError(
        ErrorCode.TypeMismatch,
        `expected clientData type ${expectedType}, got ${clientData.type}`,
      );
    }

    // Single-use, TTL-bounded challenge consumption happens before any
    // policy rejection so a challenge can never be presented twice.
    this.#challengeStore.consume(clientData.challenge, now);
    this.#assertOrigin(clientData);
    return clientData;
  }

  #assertOrigin(clientData: ParsedClientData): void {
    if (clientData.crossOrigin) {
      const allowlist = this.#originPolicy.crossOriginAllowlist ?? [];
      const binding = allowlist.find(
        (entry) =>
          entry.topOrigin === clientData.topOrigin &&
          entry.origin === clientData.origin,
      );
      if (binding === undefined) {
        throw new OriginError(
          clientData.topOrigin === null
            ? ErrorCode.CrossOriginRejected
            : ErrorCode.TopOriginRejected,
          `cross-origin ceremony not allowlisted (origin=${clientData.origin}, topOrigin=${String(clientData.topOrigin)})`,
        );
      }
      return;
    }

    if (clientData.topOrigin !== null) {
      throw new OriginError(
        ErrorCode.TopOriginRejected,
        "topOrigin must not be present on a same-origin ceremony",
      );
    }
    if (!this.#originPolicy.allowedOrigins.includes(clientData.origin)) {
      throw new OriginError(
        ErrorCode.OriginRejected,
        `origin ${clientData.origin} is not allowlisted`,
      );
    }
  }

  #assertRpIdHash(authData: ParsedAuthenticatorData): void {
    if (!constantTimeEqual(authData.rpIdHash, this.#expectedRpIdHash)) {
      throw new PolicyError(
        ErrorCode.RpIdHashMismatch,
        "rpIdHash does not equal SHA-256(rpId)",
      );
    }
  }

  #assertCeremonyFlags(authData: ParsedAuthenticatorData): void {
    if (!authData.up) {
      throw new PolicyError(
        ErrorCode.FlagsPolicyViolation,
        "user present (UP) flag must be set",
      );
    }
    if (this.#requireUserVerification && !authData.uv) {
      throw new PolicyError(
        ErrorCode.UserVerificationRequired,
        "user verified (UV) flag is required by policy",
      );
    }
    // BS=1 is only legal when BE=1.
    if (authData.bs && !authData.be) {
      throw new PolicyError(
        ErrorCode.FlagsPolicyViolation,
        "backup state (BS) set while backup eligibility (BE) is clear",
      );
    }
  }

  #parseAttestationObject(raw: Uint8Array): AttestationObject {
    let decoded: unknown;
    try {
      decoded = decodeCbor(raw);
    } catch (cause) {
      throw new AttestationError("attestationObject is not deterministic CBOR", {
        cause,
      });
    }
    if (!isCborMap(decoded)) {
      throw new AttestationError("attestationObject must be a CBOR map");
    }
    const format = decoded.get("fmt");
    const statement = decoded.get("attStmt");
    const authData = decoded.get("authData");
    if (typeof format !== "string") {
      throw new AttestationError("attestationObject fmt must be a text string");
    }
    if (!isCborMap(statement)) {
      throw new AttestationError("attestationObject attStmt must be a CBOR map");
    }
    if (!(authData instanceof Uint8Array)) {
      throw new AttestationError("attestationObject authData must be a byte string");
    }
    return { format, statement, authenticatorData: authData };
  }

  #verifyAttestationStatement(
    attestationObject: AttestationObject,
    authData: ParsedAuthenticatorData,
    clientData: ParsedClientData,
    cosePublicKey: CosePublicKey,
    aaguid: Uint8Array,
    now: number,
  ): void {
    const clientDataHash = createHash("sha256").update(clientData.raw).digest();
    const signedData = concatBytes([authData.raw, clientDataHash]);

    switch (attestationObject.format) {
      case "none": {
        if (attestationObject.statement.size !== 0) {
          throw new AttestationError("none attestation requires an empty attStmt map");
        }
        return;
      }
      case "packed": {
        const packed = parsePackedStatement(attestationObject.statement, now);
        if (packed.alg !== cosePublicKey.alg) {
          throw new AttestationError(
            `packed alg ${packed.alg} does not match credential alg ${cosePublicKey.alg}`,
          );
        }
        if (packed.certificate === null) {
          // Self attestation: the credential key itself signs the statement.
          verifyCoseSignature(cosePublicKey, signedData, packed.signature);
          return;
        }
        const certificateKey = certificatePublicKey(packed.certificate);
        const certificateCoseKey: CosePublicKey = Object.freeze({
          alg: packed.alg,
          key: certificateKey,
          coseKey: new CborMap([]),
        });
        assertAaguidExtension(packed.certificate, aaguid);
        verifyCoseSignature(certificateCoseKey, signedData, packed.signature);
        return;
      }
      default:
        throw new AttestationError(
          `unsupported attestation format ${attestationObject.format}`,
        );
    }
  }
}

function freezeCredential(
  stored: StoredCredential,
  authData: ParsedAuthenticatorData,
): StoredCredential {
  return Object.freeze({
    ...stored,
    signCount: authData.signCount,
    backupState: authData.bs,
    userVerified: authData.uv,
    frozen: true,
  });
}

function constantTimeEqual(left: Uint8Array, right: Uint8Array): boolean {
  if (left.length !== right.length) {
    return false;
  }
  return timingSafeEqual(left, right);
}
