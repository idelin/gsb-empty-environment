import { resolveQuery } from './apq.ts';
import { GateError, isPlainObject } from './errors.ts';
import { parseGraphQL, type ParsedOperation } from './graphql.ts';
import type { PersistedQueryRegistry } from './manifest.ts';
import { TokenBucket } from './token-bucket.ts';
import { validateVariables } from './variables.ts';

/**
 * 批处理安全门禁。
 * 数组中的每一条子查询都会被独立展开、解析、校验变量、计费，
 * 全部通过后才在统一令牌桶上原子扣费，任何一项失败都不产生扣费副作用。
 */

export interface GraphQLRequestShape {
  query?: unknown;
  variables?: unknown;
  operationName?: unknown;
  extensions?: unknown;
}

export interface GatePolicy {
  /** 预签名只读清单；严格模式下必填。 */
  registry?: PersistedQueryRegistry;
  /** 严格白名单模式（默认开启）：拒绝一切未在清单内的原文/动态注册查询。 */
  requirePersisted?: boolean;
  /** 单个批处理数组允许的最大条目数。 */
  maxBatchEntries: number;
  /** 全批共享的统一令牌桶。 */
  tokenBucket: TokenBucket;
  /** 单批总复杂度预算（所有子查询复杂度之和的硬上限）。 */
  complexityBudget: number;
  /** 高敏感 Mutation 根字段名，命中后禁止在同一批次重复堆叠。 */
  sensitiveMutationRoots?: readonly string[];
  /** 单批允许的高敏感 Mutation 条目总数，默认 1。 */
  maxSensitiveMutationsPerBatch?: number;
  /** 是否禁止单条 Mutation 携带多个根字段（默认开启）。 */
  forbidMultiFieldMutation?: boolean;
  /** 每条子查询的令牌成本，默认 1。 */
  tokenCostPerEntry?: number;
}

export interface EvaluatedEntry {
  index: number;
  query: string;
  variables: Record<string, unknown>;
  operationName?: string;
  sha256Hash?: string;
  fromRegistry: boolean;
  operation: ParsedOperation;
  complexity: number;
  tokenCost: number;
}

export interface GateDecision {
  entries: EvaluatedEntry[];
  totalComplexity: number;
  totalTokenCost: number;
  /** 子查询数量；单请求恒为 1，批处理为数组长度。 */
  entryCount: number;
}

const DEFAULT_SENSITIVE_ROOTS = [
  'login',
  'loginWithSms',
  'verifyOtp',
  'confirmOtp',
  'sendOtp',
  'resetPassword',
  'changePassword',
  'redeemCode',
  'transferFunds',
  'deleteAccount',
] as const;

function positiveInteger(value: number, field: string): number {
  if (!Number.isInteger(value) || value <= 0) {
    throw new TypeError(`${field} must be a positive integer`);
  }
  return value;
}

export class SecurityGate {
  private readonly registry: PersistedQueryRegistry | undefined;
  private readonly requirePersisted: boolean;
  private readonly maxBatchEntries: number;
  private readonly tokenBucket: TokenBucket;
  private readonly complexityBudget: number;
  private readonly sensitiveRoots: ReadonlySet<string>;
  private readonly maxSensitiveMutationsPerBatch: number;
  private readonly forbidMultiFieldMutation: boolean;
  private readonly tokenCostPerEntry: number;

  constructor(policy: GatePolicy) {
    this.registry = policy.registry;
    this.requirePersisted = policy.requirePersisted ?? true;
    if (this.requirePersisted && this.registry === undefined) {
      throw new TypeError(
        'requirePersisted mode requires a signed PersistedQueryRegistry; pass requirePersisted:false for explicit loose mode',
      );
    }
    this.maxBatchEntries = positiveInteger(policy.maxBatchEntries, 'maxBatchEntries');
    this.complexityBudget = positiveInteger(policy.complexityBudget, 'complexityBudget');
    if (!(policy.tokenBucket instanceof TokenBucket)) {
      throw new TypeError('tokenBucket must be a TokenBucket instance');
    }
    this.tokenBucket = policy.tokenBucket;
    this.sensitiveRoots = new Set(policy.sensitiveMutationRoots ?? DEFAULT_SENSITIVE_ROOTS);
    this.maxSensitiveMutationsPerBatch = positiveInteger(
      policy.maxSensitiveMutationsPerBatch ?? 1,
      'maxSensitiveMutationsPerBatch',
    );
    this.forbidMultiFieldMutation = policy.forbidMultiFieldMutation ?? true;
    this.tokenCostPerEntry = positiveInteger(
      policy.tokenCostPerEntry ?? 1,
      'tokenCostPerEntry',
    );
  }

  /**
   * 评估单个 GraphQL 请求或 JSON 数组批处理。
   * 拒绝时抛出带 `code`/`entryIndex` 的 {@link GateError}；通过时返回计费明细。
   */
  evaluate(body: unknown): GateDecision {
    const requests = this.normalizeBatch(body);
    const evaluated: EvaluatedEntry[] = [];
    const sensitiveCounts = new Map<string, number>();
    let totalComplexity = 0;

    requests.forEach((request, index) => {
      if (!isPlainObject(request)) {
        throw new GateError('BAD_REQUEST', 'each batch entry must be a GraphQL request object', {
          entryIndex: index,
        });
      }

      const operationName = this.readOperationName(request.operationName, index);
      const resolved = resolveQuery({
        query: request.query,
        extensions: request.extensions,
        registry: this.registry,
        requirePersisted: this.requirePersisted,
        entryIndex: index,
      });

      const document = parseGraphQL(resolved.query);
      const operation = this.selectOperation(document.operations, operationName, index);
      const variables = validateVariables(operation.variableDefinitions, request.variables, index);

      if (operation.type === 'mutation') {
        this.guardMutation(operation, sensitiveCounts, index);
      }

      const complexity =
        resolved.manifestEntry?.complexity ?? positiveInteger(operation.fieldCount, 'complexity');
      totalComplexity += complexity;

      evaluated.push({
        index,
        query: resolved.query,
        variables,
        ...(operationName !== undefined ? { operationName } : {}),
        ...(resolved.sha256Hash !== undefined ? { sha256Hash: resolved.sha256Hash } : {}),
        fromRegistry: resolved.fromRegistry,
        operation,
        complexity,
        tokenCost: this.tokenCostPerEntry,
      });
    });

    for (const [field, count] of sensitiveCounts) {
      if (count > 1) {
        throw new GateError(
          'MUTATION_STACKING',
          `sensitive mutation "${field}" is stacked ${count} times in one batch; duplicates are forbidden`,
          { details: { rootField: field, occurrences: count } },
        );
      }
    }
    const sensitiveTotal = [...sensitiveCounts.values()].reduce((sum, count) => sum + count, 0);
    if (sensitiveTotal > this.maxSensitiveMutationsPerBatch) {
      throw new GateError(
        'MUTATION_STACKING',
        `batch contains ${sensitiveTotal} sensitive mutation call(s); limit is ${this.maxSensitiveMutationsPerBatch}`,
        { details: { sensitiveMutationCalls: sensitiveTotal, limit: this.maxSensitiveMutationsPerBatch } },
      );
    }

    if (totalComplexity > this.complexityBudget) {
      throw new GateError(
        'COMPLEXITY_BUDGET_EXCEEDED',
        `total batch complexity ${totalComplexity} exceeds budget ${this.complexityBudget}`,
        {
          status: 422,
          details: { totalComplexity, budget: this.complexityBudget },
        },
      );
    }

    const totalTokenCost = evaluated.length * this.tokenCostPerEntry;
    if (!this.tokenBucket.tryTake(totalTokenCost)) {
      throw new GateError(
        'RATE_LIMITED',
        `rate limit exceeded: batch of ${evaluated.length} entry/entries requires ${totalTokenCost} tokens`,
        { status: 429, details: { requiredTokens: totalTokenCost, entryCount: evaluated.length } },
      );
    }

    return {
      entries: evaluated,
      totalComplexity,
      totalTokenCost,
      entryCount: evaluated.length,
    };
  }

  private normalizeBatch(body: unknown): unknown[] {
    if (Array.isArray(body)) {
      if (body.length === 0) {
        throw new GateError('BATCH_EMPTY', 'GraphQL batch must contain at least one entry');
      }
      if (body.length > this.maxBatchEntries) {
        throw new GateError(
          'BATCH_TOO_LARGE',
          `batch size ${body.length} exceeds maximum of ${this.maxBatchEntries}`,
          { details: { batchSize: body.length, limit: this.maxBatchEntries } },
        );
      }
      return body;
    }
    if (isPlainObject(body)) {
      return [body];
    }
    throw new GateError('BAD_REQUEST', 'request body must be a GraphQL request object or an array');
  }

  private readOperationName(value: unknown, entryIndex: number): string | undefined {
    if (value === undefined || value === null) {
      return undefined;
    }
    if (typeof value !== 'string' || value.length === 0) {
      throw new GateError('BAD_REQUEST', 'operationName must be a non-empty string', {
        entryIndex,
      });
    }
    return value;
  }

  private selectOperation(
    operations: ParsedOperation[],
    operationName: string | undefined,
    entryIndex: number,
  ): ParsedOperation {
    if (operationName !== undefined) {
      const match = operations.find((operation) => operation.name === operationName);
      if (match === undefined) {
        throw new GateError('BAD_REQUEST', `operation "${operationName}" is not defined in the document`, {
          entryIndex,
        });
      }
      return match;
    }
    if (operations.length === 1) {
      return operations[0];
    }
    throw new GateError(
      'BAD_REQUEST',
      'operationName is required when the document contains multiple operations',
      { entryIndex },
    );
  }

  private guardMutation(
    operation: ParsedOperation,
    sensitiveCounts: Map<string, number>,
    entryIndex: number,
  ): void {
    if (this.forbidMultiFieldMutation && operation.rootFieldNames.length > 1) {
      throw new GateError(
        'MULTI_FIELD_MUTATION',
        `mutation "${operation.name ?? 'anonymous'}" bundles ${operation.rootFieldNames.length} root fields; only one root field per mutation is allowed`,
        {
          entryIndex,
          details: { rootFields: [...operation.rootFieldNames] },
        },
      );
    }
    for (const field of operation.rootFieldNames) {
      if (this.sensitiveRoots.has(field)) {
        sensitiveCounts.set(field, (sensitiveCounts.get(field) ?? 0) + 1);
      }
    }
  }
}
