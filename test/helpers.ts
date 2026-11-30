import {
  buildSignedManifest,
  Ed25519ManifestSigner,
  Ed25519ManifestVerifier,
  generateEd25519KeyPair,
  PersistedQueryRegistry,
  sha256Hex,
} from '../src/index.ts';
import type { SignedManifest } from '../src/index.ts';

export const OTP_QUERY = `# OTP 校验（高敏感 mutation）
mutation VerifyOtp($code: String!, $deviceId: ID!) {
  verifyOtp(code: $code, deviceId: $deviceId) {
    token
    expiresAt
  }
}`;

export const OTP_QUERY_HASH = sha256Hex(OTP_QUERY);

export const LOGIN_QUERY = `mutation Login($email: String!, $password: String!) {
  login(email: $email, password: $password) {
    token
  }
}`;

export const LOGIN_QUERY_HASH = sha256Hex(LOGIN_QUERY);

export const ACCOUNT_QUERY = `query Account($id: ID!) {
  account(id: $id) {
    id
    email
    roles
  }
}`;

export const ACCOUNT_QUERY_HASH = sha256Hex(ACCOUNT_QUERY);

export const INT_QUERY = `query Range($limit: Int!, $tags: [String!]) {
  range(limit: $limit, tags: $tags) {
    total
  }
}`;

export const INT_QUERY_HASH = sha256Hex(INT_QUERY);

export const MULTI_MUTATION = `mutation Bundle($a: String!, $b: String!) {
  verifyOtp(code: $a) { token }
  resetPassword(code: $b) { ok }
}`;

export const MULTI_MUTATION_HASH = sha256Hex(MULTI_MUTATION);

const keyPair = generateEd25519KeyPair();
export const SIGNER = new Ed25519ManifestSigner(keyPair.privateKey, 'test-key-1');
export const VERIFIER = new Ed25519ManifestVerifier(keyPair.publicKey, 'test-key-1');

export function buildManifest(queries: string[]): SignedManifest {
  return buildSignedManifest(SIGNER, {
    keyId: 'test-key-1',
    issuedAt: '2026-12-01T00:00:00.000Z',
    entries: queries.map((query) => ({ query })),
  });
}

export function loadRegistry(manifest: SignedManifest): PersistedQueryRegistry {
  return PersistedQueryRegistry.load(manifest, VERIFIER);
}

export const DEFAULT_MANIFEST = buildManifest([
  OTP_QUERY,
  LOGIN_QUERY,
  ACCOUNT_QUERY,
  INT_QUERY,
  MULTI_MUTATION,
]);

export const DEFAULT_REGISTRY = loadRegistry(DEFAULT_MANIFEST);
