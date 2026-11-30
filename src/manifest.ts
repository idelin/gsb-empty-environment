import {
  createHmac,
  createPrivateKey,
  createPublicKey,
  generateKeyPairSync,
  sign,
  verify,
  type KeyObject,
} from 'node:crypto';
import { GateError, isPlainObject } from './errors.ts';
import { isSha256Hex, safeEqualHex, sha256Hex } from './hash.ts';

/**
 * 预签名只读清单。所有允许执行的持久化查询必须在部署期进入本清单，
 * 运行期不提供任何注册/覆盖入口，从根上消灭 APQ 注册投毒。
 */

export interface ManifestEntry {
  /** 查询原文的 SHA-256（小写 hex），同时作为清单主键。 */
  sha256Hash: string;
  /** 完整 GraphQL 查询原文。 */
  query: string;
  /** 可选：预签名复杂度，权威值，优先于解析估算。 */
  complexity?: number;
  /** 可选：预签名操作名。 */
  operationName?: string;
}

export interface SignedManifest {
  version: 1;
  algorithm: 'Ed25519' | 'HMAC-SHA256';
  keyId: string;
  issuedAt: string;
  entries: ManifestEntry[];
  /** base64url 签名，覆盖除 signature 外的全部字段（规范化 JSON）。 */
  signature: string;
}

/** 用于离线构建/签名清单的载荷（不含签名）。 */
export type UnsignedManifest = Omit<SignedManifest, 'signature'>;

export interface ManifestSigner {
  readonly algorithm: 'Ed25519' | 'HMAC-SHA256';
  sign(payload: UnsignedManifest): string;
}

export interface ManifestVerifier {
  readonly algorithm: 'Ed25519' | 'HMAC-SHA256';
  verify(payload: UnsignedManifest, signature: string): boolean;
}

function canonicalStringify(value: unknown): string {
  if (value === null || typeof value !== 'object') {
    return JSON.stringify(value ?? null);
  }
  if (Array.isArray(value)) {
    return `[${value.map((element) => canonicalStringify(element)).join(',')}]`;
  }
  const record = value as Record<string, unknown>;
  const keys = Object.keys(record)
    .filter((key) => key !== 'signature')
    .sort();
  const body = keys.map((key) => `${JSON.stringify(key)}:${canonicalStringify(record[key])}`);
  return `{${body.join(',')}}`;
}

function signingPayload(manifest: SignedManifest | UnsignedManifest): UnsignedManifest {
  return {
    version: manifest.version,
    algorithm: manifest.algorithm,
    keyId: manifest.keyId,
    issuedAt: manifest.issuedAt,
    entries: manifest.entries.map((entry) => ({ ...entry })),
  };
}

function toBase64Url(buffer: Buffer): string {
  return buffer.toString('base64url');
}

export class Ed25519ManifestSigner implements ManifestSigner {
  readonly algorithm = 'Ed25519' as const;
  private readonly privateKey: KeyObject;
  readonly keyId: string;

  constructor(privateKey: KeyObject, keyId: string) {
    this.privateKey = privateKey;
    this.keyId = keyId;
  }

  sign(payload: UnsignedManifest): string {
    return toBase64Url(sign(null, Buffer.from(canonicalStringify(payload)), this.privateKey));
  }
}

export class Ed25519ManifestVerifier implements ManifestVerifier {
  readonly algorithm = 'Ed25519' as const;
  private readonly publicKey: KeyObject;
  readonly keyId: string;

  constructor(publicKey: KeyObject, keyId: string) {
    this.publicKey = publicKey;
    this.keyId = keyId;
  }

  verify(payload: UnsignedManifest, signature: string): boolean {
    try {
      return verify(
        null,
        Buffer.from(canonicalStringify(payload)),
        this.publicKey,
        Buffer.from(signature, 'base64url'),
      );
    } catch {
      return false;
    }
  }
}

export class HmacManifestSigner implements ManifestSigner {
  readonly algorithm = 'HMAC-SHA256' as const;
  private readonly secret: Buffer | string;
  readonly keyId: string;

  constructor(secret: Buffer | string, keyId: string) {
    this.secret = secret;
    this.keyId = keyId;
  }

  sign(payload: UnsignedManifest): string {
    return toBase64Url(createHmac('sha256', this.secret).update(canonicalStringify(payload)).digest());
  }
}

export class HmacManifestVerifier implements ManifestVerifier {
  readonly algorithm = 'HMAC-SHA256' as const;
  private readonly secret: Buffer | string;
  readonly keyId: string;

  constructor(secret: Buffer | string, keyId: string) {
    this.secret = secret;
    this.keyId = keyId;
  }

  verify(payload: UnsignedManifest, signature: string): boolean {
    let expected: Buffer;
    try {
      expected = createHmac('sha256', this.secret).update(canonicalStringify(payload)).digest();
    } catch {
      return false;
    }
    const provided = Buffer.from(signature, 'base64url');
    if (provided.length !== expected.length) {
      return false;
    }
    return provided.equals(expected);
  }
}

/** 生成测试/部署用 Ed25519 密钥对（仅本地 crypto，无网络）。 */
export function generateEd25519KeyPair(): {
  publicKey: KeyObject;
  privateKey: KeyObject;
} {
  return generateKeyPairSync('ed25519');
}

export function importEd25519PublicKey(pem: string | Buffer): KeyObject {
  return createPublicKey(pem);
}

export function importEd25519PrivateKey(pem: string | Buffer): KeyObject {
  return createPrivateKey(pem);
}

/** 离线构建工具：补齐每条记录的哈希并签名，产出可分发的只读清单。 */
export function buildSignedManifest(
  signer: ManifestSigner,
  options: { keyId?: string; issuedAt?: string; entries: Array<Omit<ManifestEntry, 'sha256Hash'> & { sha256Hash?: string }> },
): SignedManifest {
  const entries: ManifestEntry[] = options.entries.map((entry) => {
    const computed = sha256Hex(entry.query);
    if (entry.sha256Hash !== undefined && !safeEqualHex(entry.sha256Hash, computed)) {
      throw new GateError(
        'MANIFEST_INVALID',
        'manifest entry sha256Hash does not match the query body',
        { details: { provided: entry.sha256Hash, computed } },
      );
    }
    const normalized: ManifestEntry = {
      sha256Hash: computed,
      query: entry.query,
    };
    if (entry.complexity !== undefined) {
      normalized.complexity = entry.complexity;
    }
    if (entry.operationName !== undefined) {
      normalized.operationName = entry.operationName;
    }
    return normalized;
  });

  const payload: UnsignedManifest = {
    version: 1,
    algorithm: signer.algorithm,
    keyId: options.keyId ?? signer.keyId,
    issuedAt: options.issuedAt ?? new Date(0).toISOString(),
    entries,
  };
  return { ...payload, signature: signer.sign(payload) };
}

function validateEntryShape(value: unknown, index: number): ManifestEntry {
  if (!isPlainObject(value)) {
    throw new GateError('MANIFEST_INVALID', `manifest entries[${index}] must be an object`);
  }
  const { sha256Hash, query, complexity, operationName } = value;
  if (typeof query !== 'string' || query.trim().length === 0) {
    throw new GateError('MANIFEST_INVALID', `manifest entries[${index}].query must be a non-empty string`);
  }
  if (!isSha256Hex(sha256Hash)) {
    throw new GateError('MANIFEST_INVALID', `manifest entries[${index}].sha256Hash is not a valid SHA-256 hex`);
  }
  const normalizedHash = (sha256Hash as string).toLowerCase();
  if (!safeEqualHex(normalizedHash, sha256Hex(query))) {
    throw new GateError(
      'MANIFEST_INVALID',
      `manifest entries[${index}].sha256Hash does not match its query body`,
    );
  }
  const entry: ManifestEntry = { sha256Hash: normalizedHash, query };
  if (complexity !== undefined) {
    if (!Number.isInteger(complexity) || complexity <= 0) {
      throw new GateError('MANIFEST_INVALID', `manifest entries[${index}].complexity must be a positive integer`);
    }
    entry.complexity = complexity;
  }
  if (operationName !== undefined) {
    if (typeof operationName !== 'string' || operationName.length === 0) {
      throw new GateError('MANIFEST_INVALID', `manifest entries[${index}].operationName must be a non-empty string`);
    }
    entry.operationName = operationName;
  }
  return entry;
}

function deepFreeze<T>(value: T): T {
  if (value !== null && typeof value === 'object') {
    for (const key of Object.keys(value)) {
      deepFreeze((value as Record<string, unknown>)[key]);
    }
    Object.freeze(value);
  }
  return value;
}

/**
 * 运行期只读注册表：加载时强制验签、校验哈希一致性并深冻结。
 */
export class PersistedQueryRegistry {
  private readonly byHash = new Map<string, ManifestEntry>();
  readonly manifest: SignedManifest;

  private constructor(manifest: SignedManifest) {
    this.manifest = manifest;
    for (const entry of manifest.entries) {
      this.byHash.set(entry.sha256Hash, entry);
    }
    deepFreeze(this.manifest);
    this.byHash.clear = (): never => {
      throw new TypeError('PersistedQueryRegistry is read-only');
    };
    this.byHash.set = (): never => {
      throw new TypeError('PersistedQueryRegistry is read-only');
    };
    this.byHash.delete = (): never => {
      throw new TypeError('PersistedQueryRegistry is read-only');
    };
    Object.freeze(this.byHash);
    Object.freeze(this);
  }

  static load(manifest: unknown, verifier: ManifestVerifier): PersistedQueryRegistry {
    if (!isPlainObject(manifest)) {
      throw new GateError('MANIFEST_INVALID', 'manifest must be an object');
    }
    if (manifest.version !== 1) {
      throw new GateError('MANIFEST_INVALID', 'unsupported manifest version');
    }
    if (manifest.algorithm !== verifier.algorithm) {
      throw new GateError(
        'MANIFEST_SIGNATURE_INVALID',
        `manifest algorithm "${String(manifest.algorithm)}" does not match verifier "${verifier.algorithm}"`,
      );
    }
    if (typeof manifest.keyId !== 'string' || manifest.keyId !== verifier.keyId) {
      throw new GateError('MANIFEST_SIGNATURE_INVALID', 'manifest keyId does not match verifier keyId');
    }
    if (typeof manifest.signature !== 'string' || manifest.signature.length === 0) {
      throw new GateError('MANIFEST_SIGNATURE_INVALID', 'manifest signature is missing');
    }
    if (!Array.isArray(manifest.entries) || manifest.entries.length === 0) {
      throw new GateError('MANIFEST_INVALID', 'manifest must contain a non-empty entries array');
    }

    const entries = manifest.entries.map((entry, index) => validateEntryShape(entry, index));
    const seen = new Set<string>();
    for (const entry of entries) {
      if (seen.has(entry.sha256Hash)) {
        throw new GateError('MANIFEST_INVALID', `duplicate sha256Hash in manifest: ${entry.sha256Hash}`);
      }
      seen.add(entry.sha256Hash);
    }

    const candidate = { ...(manifest as SignedManifest), entries };
    if (!verifier.verify(signingPayload(candidate), manifest.signature as string)) {
      throw new GateError('MANIFEST_SIGNATURE_INVALID', 'manifest signature verification failed');
    }

    return new PersistedQueryRegistry(candidate);
  }

  get(sha256Hash: string): ManifestEntry | undefined {
    return this.byHash.get(sha256Hash.toLowerCase());
  }

  has(sha256Hash: string): boolean {
    return this.byHash.has(sha256Hash.toLowerCase());
  }

  get size(): number {
    return this.byHash.size;
  }
}
