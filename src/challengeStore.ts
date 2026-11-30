import { createHash, timingSafeEqual } from "node:crypto";
import { WebAuthnEngineError, ErrorCode } from "./errors.ts";

interface PendingChallenge {
  readonly hash: Uint8Array;
  readonly expiresAt: number;
}

export interface ChallengeStore {
  issue(challenge: Uint8Array, ttlMs: number, now?: number): void;
  consume(challenge: Uint8Array, now?: number): void;
  readonly size: number;
}

/**
 * In-memory single-use challenge store.
 *
 * Challenges are indexed by SHA-256 hash so raw secrets never sit in memory
 * as map keys. `consume` deletes the entry before any other check, making a
 * challenge single-use even if it is expired or otherwise invalid.
 */
export class InMemoryChallengeStore implements ChallengeStore {
  readonly #pending = new Map<string, PendingChallenge>();

  get size(): number {
    return this.#pending.size;
  }

  issue(challenge: Uint8Array, ttlMs: number, now: number = Date.now()): void {
    if (!(challenge instanceof Uint8Array) || challenge.length === 0) {
      throw new TypeError("challenge must be a non-empty byte sequence");
    }
    if (!Number.isInteger(ttlMs) || ttlMs <= 0) {
      throw new TypeError("ttlMs must be a positive integer");
    }
    const hash = hashChallenge(challenge);
    this.#pending.set(encodeKey(hash), { hash, expiresAt: now + ttlMs });
  }

  consume(challenge: Uint8Array, now: number = Date.now()): void {
    const hash = hashChallenge(challenge);
    const key = encodeKey(hash);
    const pending = this.#pending.get(key);
    // Remove unconditionally: a challenge can never be presented twice.
    this.#pending.delete(key);
    if (pending === undefined) {
      throw new WebAuthnEngineError(
        ErrorCode.ChallengeNotFound,
        "challenge was not issued or has already been consumed",
      );
    }
    if (!timingSafeEqual(pending.hash, hash)) {
      throw new WebAuthnEngineError(
        ErrorCode.ChallengeNotFound,
        "challenge mismatch",
      );
    }
    if (now >= pending.expiresAt) {
      throw new WebAuthnEngineError(
        ErrorCode.ChallengeExpired,
        "challenge has expired",
      );
    }
  }
}

function hashChallenge(challenge: Uint8Array): Uint8Array {
  return createHash("sha256").update(challenge).digest();
}

function encodeKey(hash: Uint8Array): string {
  return Array.from(hash, (byte) => byte.toString(16).padStart(2, "0")).join("");
}
