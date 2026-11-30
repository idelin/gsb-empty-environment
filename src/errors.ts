/**
 * 结构化错误码：网关宿主可直接映射为 HTTP 状态码与审计日志。
 */
export type GateErrorCode =
  | 'BAD_REQUEST'
  | 'GRAPHQL_SYNTAX_ERROR'
  | 'APQ_HASH_MALFORMED'
  | 'APQ_HASH_MISMATCH'
  | 'APQ_EMPTY_QUERY'
  | 'PERSISTED_QUERY_NOT_ALLOWED'
  | 'QUERY_NOT_WHITELISTED'
  | 'MANIFEST_INVALID'
  | 'MANIFEST_SIGNATURE_INVALID'
  | 'BATCH_EMPTY'
  | 'BATCH_TOO_LARGE'
  | 'RATE_LIMITED'
  | 'COMPLEXITY_BUDGET_EXCEEDED'
  | 'MUTATION_STACKING'
  | 'MULTI_FIELD_MUTATION'
  | 'UNDEFINED_VARIABLE'
  | 'VARIABLE_TYPE_MISMATCH';

export interface GateErrorOptions {
  status?: number;
  entryIndex?: number;
  details?: Record<string, unknown>;
}

/**
 * 所有门禁拒绝均抛出本错误。`entryIndex` 指向批处理数组中的违规子查询。
 */
export class GateError extends Error {
  readonly code: GateErrorCode;
  readonly status: number;
  readonly entryIndex?: number;
  readonly details?: Record<string, unknown>;

  constructor(code: GateErrorCode, message: string, options: GateErrorOptions = {}) {
    super(message);
    this.name = 'GateError';
    this.code = code;
    this.status = options.status ?? 400;
    if (options.entryIndex !== undefined) {
      this.entryIndex = options.entryIndex;
    }
    if (options.details !== undefined) {
      this.details = options.details;
    }
    Object.freeze(this);
  }
}

export function isPlainObject(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null && !Array.isArray(value);
}
