import { GateError, isPlainObject } from './errors.ts';
import { isSha256Hex, safeEqualHex, sha256Hex } from './hash.ts';
import type { ManifestEntry, PersistedQueryRegistry } from './manifest.ts';

/**
 * 自动持久化查询（APQ）完整性门禁。
 * 设计原则：运行期不存在“注册”写路径；带查询体的 APQ 请求只能证明身份，
 * 绝不能创建或覆盖任何 `sha256Hash -> query` 映射。
 */

export interface PersistedQueryExtension {
  version: number;
  sha256Hash: string;
}

export function extractPersistedQuery(
  extensions: unknown,
  entryIndex: number,
): PersistedQueryExtension | undefined {
  if (extensions === undefined || extensions === null) {
    return undefined;
  }
  if (!isPlainObject(extensions)) {
    throw new GateError('BAD_REQUEST', 'extensions must be an object', { entryIndex });
  }
  const persisted = extensions.persistedQuery;
  if (persisted === undefined || persisted === null) {
    return undefined;
  }
  if (!isPlainObject(persisted)) {
    throw new GateError('APQ_HASH_MALFORMED', 'extensions.persistedQuery must be an object', {
      entryIndex,
    });
  }
  if (persisted.version !== 1) {
    throw new GateError('APQ_HASH_MALFORMED', 'persistedQuery.version must be 1', {
      entryIndex,
      details: { version: persisted.version },
    });
  }
  if (!isSha256Hex(persisted.sha256Hash)) {
    throw new GateError(
      'APQ_HASH_MALFORMED',
      'persistedQuery.sha256Hash must be a 64-character hex SHA-256 digest',
      { entryIndex, details: { sha256Hash: persisted.sha256Hash } },
    );
  }
  return { version: 1, sha256Hash: String(persisted.sha256Hash).toLowerCase() };
}

export interface ResolveQueryInput {
  query: unknown;
  extensions: unknown;
  registry: PersistedQueryRegistry | undefined;
  /** 严格白名单模式：只接受清单内持久化查询，拒绝一切原文查询。 */
  requirePersisted: boolean;
  entryIndex: number;
}

export interface ResolvedQuery {
  query: string;
  /** APQ 扩展存在时携带的客户端声明哈希（已规范化为小写）。 */
  sha256Hash?: string;
  fromRegistry: boolean;
  manifestEntry?: ManifestEntry;
}

export function resolveQuery(input: ResolveQueryInput): ResolvedQuery {
  const { registry, requirePersisted, entryIndex } = input;
  const extension = extractPersistedQuery(input.extensions, entryIndex);
  const rawQuery =
    typeof input.query === 'string' && input.query.trim().length > 0
      ? input.query
      : undefined;

  if (extension === undefined) {
    if (rawQuery === undefined) {
      throw new GateError('APQ_EMPTY_QUERY', 'query is empty and no persistedQuery extension was sent', {
        entryIndex,
      });
    }
    if (requirePersisted) {
      throw new GateError(
        'QUERY_NOT_WHITELISTED',
        'raw GraphQL queries are disabled; only whitelisted persisted queries are allowed',
        { entryIndex },
      );
    }
    return { query: rawQuery, fromRegistry: false };
  }

  const declaredHash = extension.sha256Hash;

  if (rawQuery !== undefined) {
    const entry = registry?.get(declaredHash);
    if (entry !== undefined) {
      // 防覆盖：同一哈希已绑定只读清单查询体，任何不同查询体都是投毒尝试。
      if (entry.query !== rawQuery) {
        throw new GateError(
          'PERSISTED_QUERY_NOT_ALLOWED',
          'refusing to overwrite an existing persisted hash with a different query body (APQ poisoning)',
          { entryIndex, details: { sha256Hash: declaredHash, reason: 'hash-override' } },
        );
      }
      return { query: rawQuery, sha256Hash: declaredHash, fromRegistry: true, manifestEntry: entry };
    }

    // 完整性：声明哈希必须精确等于查询原文 SHA-256。
    if (!safeEqualHex(declaredHash, sha256Hex(rawQuery))) {
      throw new GateError(
        'APQ_HASH_MISMATCH',
        'persistedQuery.sha256Hash does not match the SHA-256 of the supplied query body',
        { entryIndex, details: { declaredHash, computedHash: sha256Hex(rawQuery) } },
      );
    }

    // 哈希匹配但不在白名单：这就是一次动态注册尝试。
    if (requirePersisted || registry !== undefined) {
      throw new GateError(
        'QUERY_NOT_WHITELISTED',
        'dynamic registration of persisted queries is disabled; hash is not present in the signed manifest',
        { entryIndex, details: { sha256Hash: declaredHash, reason: 'dynamic-registration' } },
      );
    }
    return { query: rawQuery, sha256Hash: declaredHash, fromRegistry: false };
  }

  // 仅哈希、无查询体：只允许从预签名只读清单取回查询原文。
  if (registry === undefined) {
    throw new GateError(
      'PERSISTED_QUERY_NOT_ALLOWED',
      'persisted query lookup is unavailable: no signed manifest configured',
      { entryIndex, details: { sha256Hash: declaredHash } },
    );
  }
  const entry = registry.get(declaredHash);
  if (entry === undefined) {
    throw new GateError(
      'PERSISTED_QUERY_NOT_ALLOWED',
      'persisted query hash not found in the signed read-only manifest; client-side registration is rejected',
      { entryIndex, details: { sha256Hash: declaredHash, reason: 'unknown-hash' } },
    );
  }
  return { query: entry.query, sha256Hash: declaredHash, fromRegistry: true, manifestEntry: entry };
}
