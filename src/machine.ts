import {
  SchemaCompiler,
  jsonLiteralPrefix,
  schemaAllowsJsonKind,
  type CompiledArrayConstraint,
  type CompiledObjectConstraint,
} from './schema-compiler.ts';
import {
  createViolation,
  formatPath,
  formatPointer,
  syntaxViolation,
  type PathSegment,
} from './errors.ts';
import {
  getNumericBounds,
  integerDigitPrefixStatus,
  numberStagePrefixStatus,
  numericValueSatisfies,
} from './number-prefix.ts';
import {
  ViolationCode,
  type ByteDecision,
  type ByteInput,
  type Checkpoint,
  type ConstraintViolation,
  type MachineOptions,
  type PushOptions,
  type PushResult,
  type RestoreResult,
  type ValidationResult,
} from './types.ts';
import {
  createStringLexState,
  type CandidateRuntime,
  type ContainerFrame,
  type LiteralTokenState,
  type MachineState,
  type NumberTokenState,
  type ScalarTokenState,
  type StringLexState,
  type ValueRuntime,
} from './runtime.ts';

const WHITESPACE_BYTES = new Set([0x20, 0x09, 0x0a, 0x0d]);

export const STATE_POOL_LIMIT_BYTES = 256 * 1024;

const WILDCARD_OBJECT: CompiledObjectConstraint = {
  properties: {},
  required: [],
  additional: { kind: 'wildcard' },
  allowedKeys: null,
  forbiddenKeys: new Set<string>(),
};

const WILDCARD_ARRAY: CompiledArrayConstraint = {
  tuple: [],
  itemSchemaId: null,
  additional: { kind: 'wildcard' },
  minItems: null,
  maxItems: null,
};

function isWhitespaceByte(byte: number): boolean {
  return WHITESPACE_BYTES.has(byte);
}

function isHexDigit(byte: number): boolean {
  return (
    (byte >= 48 && byte <= 57) ||
    (byte >= 65 && byte <= 70) ||
    (byte >= 97 && byte <= 102)
  );
}

function cloneJson<T>(value: T): T {
  return JSON.parse(JSON.stringify(value)) as T;
}

interface ScalarContext {
  value: ValueRuntime;
  token: ScalarTokenState;
  frame: ContainerFrame | null;
}

interface StringStep {
  closed: boolean;
  violation: ConstraintViolation | null;
}

export class IncrementalConstraintStateMachine {
  private readonly compiler = new SchemaCompiler();
  private readonly rootId: number;
  private readonly anySchemaId: number;
  private readonly recordDecisions: boolean;
  private readonly statePoolLimitBytes: number;
  private readonly observer: ((decision: ByteDecision) => void) | null;
  private readonly trace: ByteDecision[] | null;
  private checkpointSequence = 0;
  private state: MachineState;

  constructor(schema: Parameters<SchemaCompiler['compile']>[0], options: MachineOptions = {}) {
    this.rootId = this.compiler.compile(schema);
    this.anySchemaId = this.compiler.compile({});
    this.recordDecisions = options.recordDecisions ?? false;
    this.statePoolLimitBytes = options.statePoolLimitBytes ?? STATE_POOL_LIMIT_BYTES;
    this.observer = options.onDecision ?? null;
    this.trace = this.recordDecisions ? [] : null;
    this.state = this.createInitialState();
  }

  get offset(): number {
    return this.state.offset;
  }

  get status(): MachineState['status'] {
    return this.state.status;
  }

  get violation(): ConstraintViolation | null {
    return this.state.violation;
  }

  get decisions(): readonly ByteDecision[] {
    return this.trace ?? [];
  }

  get statePoolLimitBytes(): number {
    return this.statePoolLimitBytes;
  }

  getState(): MachineState {
    return cloneJson(this.state);
  }

  getStateMemoryBytes(): number {
    return new TextEncoder().encode(JSON.stringify(this.state)).length;
  }

  feedByte(byte: number): ByteDecision {
    if (typeof byte !== 'number' || !Number.isInteger(byte) || byte < 0 || byte > 255) {
      throw new RangeError('feedByte expects an integer byte in [0, 255]');
    }

    const offset = this.state.offset + 1;
    this.state.offset = offset;

    if (this.state.status === 'rejected') {
      return this.drainRejectedDecision(offset);
    }

    if (this.state.status === 'complete') {
      if (isWhitespaceByte(byte)) return this.accept(offset, 'trailing-whitespace', []);
      return this.fail(
        createViolation({
          code: ViolationCode.TrailingContent,
          message: `根 JSON 值已经结束，随后出现非空白字节 0x${byte.toString(16).padStart(2, '0').toUpperCase()}`,
          offset,
          byte,
          segments: [],
          rule: 'single-json-document',
        }),
      );
    }

    const decision = this.transition(byte, offset);
    this.state.lastDecision = decision;
    if (this.trace) this.trace.push(decision);
    this.observer?.(decision);
    return decision;
  }

  push(chunk: ByteInput, options?: PushOptions | ((decision: ByteDecision) => void)): PushResult {
    const normalizedOptions: PushOptions =
      typeof options === 'function' ? { onDecision: options } : (options ?? {});
    const input = chunk as ArrayLike<number>;
    const length = input?.length ?? 0;

    if (this.state.status === 'rejected' && normalizedOptions.stopOnError !== false) {
      return this.toPushResult(0, null);
    }

    let processedBytes = 0;
    let lastDecision: ByteDecision | null = null;
    for (let index = 0; index < length; index += 1) {
      const byte = input[index];
      lastDecision = this.feedByte(byte);
      processedBytes += 1;
      normalizedOptions.onDecision?.(lastDecision);
      if (lastDecision.status === 'rejected' && normalizedOptions.stopOnError !== false) break;
    }

    return this.toPushResult(processedBytes, lastDecision);
  }

  write(chunk: ByteInput, options?: PushOptions | ((decision: ByteDecision) => void)): PushResult {
    return this.push(chunk, options);
  }

  append(chunk: ByteInput, options?: PushOptions | ((decision: ByteDecision) => void)): PushResult {
    return this.push(chunk, options);
  }

  feedChunk(chunk: ByteInput, options?: PushOptions | ((decision: ByteDecision) => void)): PushResult {
    return this.push(chunk, options);
  }

  finish(): ValidationResult {
    if (this.state.status === 'running') this.completeEndOfInput();
    return this.toValidationResult();
  }

  checkpoint(): Checkpoint {
    const state = cloneJson(this.state);
    const checkpoint: Checkpoint = {
      id: (this.checkpointSequence += 1),
      offset: this.state.offset,
      schemaRootId: this.rootId,
      state,
      stateBytes: new TextEncoder().encode(JSON.stringify(state)).length,
      createdAt: Date.now(),
    };
    return checkpoint;
  }

  saveCheckpoint(): Checkpoint {
    return this.checkpoint();
  }

  snapshot(): Checkpoint {
    return this.checkpoint();
  }

  restore(checkpoint: Checkpoint): RestoreResult {
    if (!checkpoint || typeof checkpoint !== 'object' || !('state' in checkpoint)) {
      throw new TypeError('A valid checkpoint created by checkpoint() is required');
    }
    this.state = cloneJson(checkpoint.state as MachineState);
    this.checkpointSequence = Math.max(this.checkpointSequence, checkpoint.id);
    return {
      restored: true,
      offset: this.state.offset,
      checkpointId: checkpoint.id,
    };
  }

  rollback(checkpoint: Checkpoint): RestoreResult {
    return this.restore(checkpoint);
  }

  loadCheckpoint(checkpoint: Checkpoint): RestoreResult {
    return this.restore(checkpoint);
  }

  createCheckpoint(): Checkpoint {
    return this.checkpoint();
  }

  restoreCheckpoint(checkpoint: Checkpoint): RestoreResult {
    return this.restore(checkpoint);
  }

  rollbackTo(checkpoint: Checkpoint): RestoreResult {
    return this.restore(checkpoint);
  }

  static validate(
    schema: Parameters<SchemaCompiler['compile']>[0],
    bytes: ByteInput,
    options: MachineOptions = {},
  ): ValidationResult {
    const machine = new IncrementalConstraintStateMachine(schema, {
      ...options,
      recordDecisions: options.recordDecisions ?? true,
    });
    machine.push(bytes);
    return machine.finish();
  }

  private createInitialState(): MachineState {
    const state: MachineState = {
      offset: -1,
      status: 'running',
      violation: null,
      stack: [],
      root: null,
      nextId: 1,
      lastDecision: null,
      finished: false,
    };
    this.state = state;
    state.root = this.createValue(this.rootId);
    return state;
  }

  private newId(): number {
    return this.state.nextId += 1;
  }

  private createValue(schemaId: number): ValueRuntime {
    return {
      id: this.newId(),
      candidates: this.expandCandidates(schemaId, [], []),
      token: null,
      frameIndex: null,
      completed: false,
      valid: false,
    };
  }

  private expandCandidates(
    schemaId: number,
    choices: CandidateRuntime['choices'],
    guardIds: number[],
  ): CandidateRuntime[] {
    const node = this.compiler.get(schemaId);
    if (node.union) {
      const candidates: CandidateRuntime[] = [];
      node.union.branches.forEach((branchId, branchIndex) => {
        candidates.push(
          ...this.expandCandidates(
            branchId,
            [...choices, { unionId: node.id, branchIndex }],
            [...guardIds, node.id],
          ),
        );
      });
      return candidates;
    }

    return [
      {
        id: this.newId(),
        schemaId,
        guardIds: [...guardIds, ...node.allOf],
        choices,
        parentCandidateId: null,
        alive: true,
        rejection: null,
        object: null,
        array: null,
      },
    ];
  }

  private toPushResult(processedBytes: number, decision: ByteDecision | null): PushResult {
    return {
      accepted: this.state.status !== 'rejected' && this.state.violation === null,
      processedBytes,
      totalOffset: this.state.offset,
      complete: this.state.status === 'complete',
      error: this.state.violation,
      decision: this.state.lastDecision ?? decision,
    };
  }

  private toValidationResult(): ValidationResult {
    return {
      valid: this.state.status === 'complete' && this.state.violation === null,
      complete: this.state.status === 'complete',
      byteLength: this.state.offset + 1,
      error: this.state.violation,
      decisions: this.trace ? [...this.trace] : undefined,
    };
  }

  private drainRejectedDecision(offset: number): ByteDecision {
    const violation = this.state.violation as ConstraintViolation;
    const decision: ByteDecision = {
      offset,
      accepted: false,
      status: 'rejected',
      phase: 'terminal-drain',
      path: violation.path,
      pointer: violation.pointer,
      violation,
    };
    this.state.lastDecision = decision;
    this.trace?.push(decision);
    this.observer?.(decision);
    return decision;
  }

  private accept(offset: number, phase: string, segments: readonly PathSegment): ByteDecision {
    const decision: ByteDecision = {
      offset,
      accepted: true,
      status: 'accepted',
      phase,
      path: formatPath(segments),
      pointer: formatPointer(segments),
      violation: null,
    };
    this.state.lastDecision = decision;
    return decision;
  }

  private fail(violation: ConstraintViolation): ByteDecision {
    this.state.status = 'rejected';
    this.state.violation = violation;
    const decision: ByteDecision = {
      offset: violation.offset,
      accepted: false,
      status: 'rejected',
      phase: this.currentPhase(),
      path: violation.path,
      pointer: violation.pointer,
      violation,
    };
    this.state.lastDecision = decision;
    return decision;
  }

  private currentFrame(): ContainerFrame | null {
    return this.state.stack[this.state.stack.length - 1] ?? null;
  }

  private currentSegments(): PathSegment[] {
    const frame = this.currentFrame();
    if (!frame) return [];
    if (frame.kind === 'object' && frame.child && frame.pendingKey !== null) {
      return [...frame.segments, frame.pendingKey];
    }
    if (frame.kind === 'array' && frame.child && frame.currentIndex !== null) {
      return [...frame.segments, frame.currentIndex];
    }
    return [...frame.segments];
  }

  private currentPhase(): string {
    const frame = this.currentFrame();
    if (frame?.key) return 'object-key';
    const scalar = this.activeScalar();
    if (scalar) return `scalar:${scalar.token.kind}`;
    return frame?.mode ?? 'root-value';
  }

  private activeScalar(): ScalarContext | null {
    const frame = this.currentFrame();
    if (frame?.child?.token) {
      return { value: frame.child, token: frame.child.token, frame };
    }
    if (!frame && this.state.root?.token) {
      return { value: this.state.root, token: this.state.root.token, frame: null };
    }
    return null;
  }

  private transition(byte: number, offset: number): ByteDecision {
    const frame = this.currentFrame();
    if (frame?.key) return this.processKeyByte(frame, byte, offset);

    const scalar = this.activeScalar();
    if (scalar) return this.processScalarByte(byte, offset, scalar);

    if (frame) return this.processFrameByte(frame, byte, offset);
    return this.processRootByte(byte, offset);
  }

  private starterKind(byte: number) {
    if (byte === 0x7b) return 'object' as const;
    if (byte === 0x5b) return 'array' as const;
    if (byte === 0x22) return 'string' as const;
    if (byte === 0x74 || byte === 0x66) return 'boolean' as const;
    if (byte === 0x6e) return 'null' as const;
    if (byte === 0x2d || (byte >= 0x30 && byte <= 0x39)) return 'number' as const;
    return null;
  }

  private processRootByte(byte: number, offset: number): ByteDecision {
    if (isWhitespaceByte(byte)) return this.accept(offset, 'root-whitespace', []);
    const kind = this.starterKind(byte);
    if (!kind) {
      return this.fail(
        syntaxViolation(
          offset,
          byte,
          `Unexpected byte 0x${byte.toString(16).padStart(2, '0').toUpperCase()} at root value start`,
          [],
        ),
      );
    }
    return this.beginValue(this.state.root as ValueRuntime, byte, offset, [], null);
  }

  private processFrameByte(frame: ContainerFrame, byte: number, offset: number): ByteDecision {
    if (isWhitespaceByte(byte)) return this.accept(offset, frame.mode, frame.segments);
    if (frame.kind === 'object') return this.processObjectStructural(frame, byte, offset);
    return this.processArrayStructural(frame, byte, offset);
  }

  private processObjectStructural(
    frame: ContainerFrame,
    byte: number,
    offset: number,
  ): ByteDecision {
    switch (frame.mode) {
      case 'objectExpectKey':
        if (byte === 0x22) return this.startKey(frame, offset);
        if (byte === 0x7d) return this.closeContainer(frame, byte, offset);
        return this.fail(
          syntaxViolation(offset, byte, 'Expected an object property name string or "}"', frame.segments),
        );
      case 'objectExpectColon':
        if (byte === 0x3a) {
          frame.mode = 'objectExpectValue';
          return this.accept(offset, frame.mode, frame.segments);
        }
        return this.fail(syntaxViolation(offset, byte, 'Expected ":" after object property key', frame.segments));
      case 'objectExpectValue':
        return this.startChildValue(frame, byte, offset);
      case 'objectAfterValue':
        if (byte === 0x2c) {
          frame.mode = 'objectExpectKey';
          frame.afterComma = true;
          return this.accept(offset, frame.mode, frame.segments);
        }
        if (byte === 0x7d) return this.closeContainer(frame, byte, offset);
        return this.fail(
          syntaxViolation(offset, byte, 'Expected "," or "}" after object property value', frame.segments),
        );
    }
  }

  private processArrayStructural(
    frame: ContainerFrame,
    byte: number,
    offset: number,
  ): ByteDecision {
    switch (frame.mode) {
      case 'arrayExpectValue':
        if (byte === 0x5d) return this.closeContainer(frame, byte, offset);
        return this.startChildValue(frame, byte, offset);
      case 'arrayAfterValue':
        if (byte === 0x2c) {
          frame.mode = 'arrayExpectValue';
          frame.afterComma = true;
          return this.accept(offset, frame.mode, frame.segments);
        }
        if (byte === 0x5d) return this.closeContainer(frame, byte, offset);
        return this.fail(
          syntaxViolation(offset, byte, 'Expected "," or "]" after array element', frame.segments),
        );
    }
  }

  private startKey(frame: ContainerFrame, offset: number): ByteDecision {
    frame.key = createStringLexState(offset);
    return this.accept(offset, 'object-key-open', frame.segments);
  }

  private processKeyByte(frame: ContainerFrame, byte: number, offset: number): ByteDecision {
    const lex = frame.key as StringLexState;
    const step = this.stepStringLex(lex, byte, offset, frame.segments);
    if (step.violation) return this.fail(step.violation);
    if (step.closed) return this.closeObjectKey(frame, offset);
    return this.accept(offset, 'object-key', frame.segments);
  }

  private closeObjectKey(frame: ContainerFrame, offset: number): ByteDecision {
    const key = frame.key?.text ?? '';
    frame.pendingKey = key;
    frame.pendingKeyOffset = offset;
    frame.key = null;
    frame.mode = 'objectExpectColon';

    const value = frame.value;
    for (const candidate of value.candidates) {
      if (!candidate.alive) continue;
      const violation = this.checkObjectKeyCandidate(candidate, key, offset, frame.segments);
      if (violation) this.killCandidate(candidate, violation);
    }

    const exhausted = this.exhaustionViolation(value, offset, 0x22, [...frame.segments, key]);
    if (exhausted) return this.fail(exhausted);
    return this.accept(offset, 'object-key-closed', [...frame.segments, key]);
  }

  private checkObjectKeyCandidate(
    candidate: CandidateRuntime,
    key: string,
    offset: number,
    segments: PathSegment[],
  ): ConstraintViolation | null {
    const node = this.compiler.get(candidate.schemaId);
    const object = node.object ?? WILDCARD_OBJECT;
    if (!object) return null;
    const keySegments = [...segments, key];

    if (object.forbiddenKeys.has(key)) {
      return createViolation({
        code: ViolationCode.ForbiddenProperty,
        message: `对象键名 "${key}" 闭合后命中禁止字段`,
        offset,
        byte: 0x22,
        segments: keySegments,
        rule: 'forbiddenProperties',
        expected: [...object.forbiddenKeys],
        actual: key,
      });
    }

    const isDeclaredProperty = Object.prototype.hasOwnProperty.call(object.properties, key);
    if (object.allowedKeys && !isDeclaredProperty && !object.allowedKeys.has(key)) {
      return createViolation({
        code: ViolationCode.AdditionalPropertyNotAllowed,
        message: `对象键 "${key}" 不在 allowedProperties 允许集合中`,
        offset,
        byte: 0x22,
        segments: keySegments,
        rule: 'allowedProperties',
        expected: [...object.allowedKeys],
        actual: key,
      });
    }

    if (isDeclaredProperty) {
      candidate.object ??= { seen: {} };
      candidate.object.seen[key] = true;
      return null;
    }

    if (object.additional.kind === 'forbid') {
      return createViolation({
        code: ViolationCode.AdditionalPropertyNotAllowed,
        message: `对象包含禁止的额外属性 "${key}"（additionalProperties=false）`,
        offset,
        byte: 0x22,
        segments: keySegments,
        rule: 'additionalProperties',
        expected: Object.keys(object.properties),
        actual: key,
      });
    }

    candidate.object ??= { seen: {} };
    candidate.object.seen[key] = true;
    return null;
  }

  private startChildValue(frame: ContainerFrame, byte: number, offset: number): ByteDecision {
    const childCandidates: CandidateRuntime[] = [];
    let childSegments: PathSegment[];

    if (frame.kind === 'object') {
      const key = frame.pendingKey ?? '';
      childSegments = [...frame.segments, key];
      for (const parent of frame.value.candidates) {
        if (!parent.alive) continue;
        const node = this.compiler.get(parent.schemaId);
        const object = node.object ?? WILDCARD_OBJECT;

        let schemaId: number | null = null;
        if (Object.prototype.hasOwnProperty.call(object.properties, key)) {
          schemaId = object.properties[key];
        } else if (object.additional.kind === 'allow') {
          schemaId = object.additional.schemaId;
        } else if (object.additional.kind === 'wildcard' || object.allowedKeys?.has(key)) {
          schemaId = this.anySchemaId;
        }

        if (schemaId === null) {
          const violation = createViolation({
            code: ViolationCode.AdditionalPropertyNotAllowed,
            message: `属性 "${key}" 没有可用的 Schema 分支`,
            offset,
            byte,
            segments: childSegments,
            rule: 'additionalProperties',
            actual: key,
          });
          this.killCandidate(parent, violation);
          continue;
        }

        for (const seed of this.expandCandidates(schemaId, [], [])) {
          seed.parentCandidateId = parent.id;
          childCandidates.push(seed);
        }
      }
    } else {
      const index = frame.elementCount;
      frame.currentIndex = index;
      childSegments = [...frame.segments, index];
      const nextCount = index + 1;

      for (const parent of frame.value.candidates) {
        if (!parent.alive) continue;
        const node = this.compiler.get(parent.schemaId);
        const array = node.array ?? WILDCARD_ARRAY;
        parent.array ??= { count: 0 };

        if (array.maxItems !== null && nextCount > array.maxItems) {
          this.killCandidate(
            parent,
            createViolation({
              code: ViolationCode.ArrayMaxItems,
              message: `数组第 ${nextCount} 个元素越过 maxItems=${array.maxItems} 的长度上限`,
              offset,
              byte,
              segments: childSegments,
              rule: 'maxItems',
              expected: { maxItems: array.maxItems, elementCount: nextCount },
              actual: nextCount,
            }),
          );
          continue;
        }

        let schemaId: number | null = null;
        if (index < array.tuple.length) {
          schemaId = array.tuple[index];
        } else if (array.itemSchemaId !== null) {
          schemaId = array.itemSchemaId;
        } else if (array.additional.kind === 'forbid') {
          this.killCandidate(
            parent,
            createViolation({
              code: ViolationCode.ArrayElementOutOfRange,
              message: `数组元素索引 ${index} 超出固定元组/允许元素范围`,
              offset,
              byte,
              segments: childSegments,
              rule: 'items',
              expected: { tupleLength: array.tuple.length },
              actual: index,
            }),
          );
          continue;
        } else if (array.additional.kind === 'allow') {
          schemaId = array.additional.schemaId;
        } else {
          schemaId = this.anySchemaId;
        }

        parent.array.count = nextCount;
        for (const seed of this.expandCandidates(schemaId, [], [])) {
          seed.parentCandidateId = parent.id;
          childCandidates.push(seed);
        }
      }

      frame.elementCount = nextCount;
    }

    if (childCandidates.length === 0) {
      const exhausted = this.exhaustionViolation(
        frame.value,
        offset,
        byte,
        this.currentSegments(),
      );
      return this.fail(
        exhausted ??
          createViolation({
            code: ViolationCode.UnionBranchesExhausted,
            message: '当前容器位置没有任何兼容 Schema 候选',
            offset,
            byte,
            segments: childSegments,
          }),
      );
    }

    const child: ValueRuntime = {
      id: this.newId(),
      candidates: childCandidates,
      token: null,
      frameIndex: null,
      completed: false,
      valid: false,
    };
    frame.child = child;
    const decision = this.beginValue(child, byte, offset, childSegments, frame);
    if (!decision.accepted) return decision;
    const reconciliation = this.reconcileChildParents(
      child,
      frame,
      offset,
      byte,
      childSegments,
    );
    if (reconciliation) return this.fail(reconciliation);
    return decision;
  }

  /**
   * A child value can contain alternatives created for several parent union
   * branches. When all alternatives belonging to one parent candidate die,
   * that parent branch must be removed immediately instead of waiting for
   * the outer container to close.
   */
  private reconcileChildParents(
    child: ValueRuntime,
    parentFrame: ContainerFrame,
    offset: number,
    byte: number | null,
    segments: PathSegment[],
  ): ConstraintViolation | null {
    const childrenByParent = new Map<number, CandidateRuntime[]>();
    for (const childCandidate of child.candidates) {
      if (childCandidate.parentCandidateId === null) continue;
      const group = childrenByParent.get(childCandidate.parentCandidateId) ?? [];
      group.push(childCandidate);
      childrenByParent.set(childCandidate.parentCandidateId, group);
    }

    for (const parentCandidate of parentFrame.value.candidates) {
      if (!parentCandidate.alive) continue;
      const childCandidates = childrenByParent.get(parentCandidate.id);
      if (!childCandidates) continue;
      if (childCandidates.some((candidate) => candidate.alive)) continue;

      const reason =
        childCandidates.find((candidate) => candidate.rejection)?.rejection ??
        createViolation({
          code: ViolationCode.UnionBranchesExhausted,
          message: '父联合分支对应的子值候选全部被淘汰',
          offset,
          byte,
          segments,
          rule: 'union-propagation',
        });
      this.killCandidate(parentCandidate, reason);
    }

    return this.exhaustionViolation(parentFrame.value, offset, byte, segments);
  }

  private beginValue(
    value: ValueRuntime,
    byte: number,
    offset: number,
    segments: PathSegment[],
    _parentFrame: ContainerFrame | null,
  ): ByteDecision {
    const kind = this.starterKind(byte);
    if (!kind) {
      return this.fail(syntaxViolation(offset, byte, 'Unexpected JSON value start byte', segments));
    }

    for (const candidate of value.candidates) {
      if (!candidate.alive || this.candidateAcceptsKind(candidate, kind)) continue;
      this.killCandidate(
        candidate,
        createViolation({
          code: ViolationCode.TypeMismatch,
          message: `字节 0x${byte.toString(16).padStart(2, '0').toUpperCase()} 开始的 ${kind} 值不满足候选类型约束`,
          offset,
          byte,
          segments,
          rule: 'type',
          expected: this.expectedKinds(candidate),
          actual: kind,
        }),
      );
    }

    const exhausted = this.exhaustionViolation(value, offset, byte, segments);
    if (exhausted) return this.fail(exhausted);

    if (kind === 'object' || kind === 'array') {
      for (const candidate of value.candidates) {
        if (!candidate.alive) continue;
        if (kind === 'object') candidate.object ??= { seen: {} };
        else candidate.array ??= { count: 0 };
      }
      const frame: ContainerFrame = {
        id: this.newId(),
        kind,
        mode: kind === 'object' ? 'objectExpectKey' : 'arrayExpectValue',
        segments: [...segments],
        value,
        child: null,
        key: null,
        pendingKey: null,
        pendingKeyOffset: null,
        currentIndex: null,
        afterComma: false,
        elementCount: 0,
      };
      value.frameIndex = this.state.stack.length;
      this.state.stack.push(frame);
      return this.accept(offset, `${kind}-start`, segments);
    }

    if (kind === 'string') {
      value.token = { kind: 'string', startOffset: offset, ...createStringLexState(offset) };
      return this.accept(offset, 'string-start', segments);
    }

    if (kind === 'boolean' || kind === 'null') {
      const expected = byte === 0x74 ? 'true' : byte === 0x66 ? 'false' : 'null';
      const token: LiteralTokenState = {
        kind: 'literal',
        startOffset: offset,
        expected,
        raw: String.fromCharCode(byte),
      };
      value.token = token;
      const violation = this.updateLiteralCandidates(value, token, offset, byte, segments);
      if (violation) return this.fail(violation);
      return this.accept(offset, `literal:${expected}`, segments);
    }

    const token = this.createNumberToken(byte, offset);
    value.token = token;
    const violation = this.updateNumberCandidates(value, token, offset, byte, segments);
    if (violation) return this.fail(violation);
    return this.accept(offset, 'number-start', segments);
  }

  private candidateAcceptsKind(candidate: CandidateRuntime, kind: string): boolean {
    const schemaIds = [candidate.schemaId, ...candidate.guardIds];
    return schemaIds.every((schemaId) =>
      schemaAllowsJsonKind(this.compiler.get(schemaId), kind as never),
    );
  }

  private expectedKinds(candidate: CandidateRuntime): unknown {
    return [candidate.schemaId, ...candidate.guardIds].flatMap((schemaId) => {
      const node = this.compiler.get(schemaId);
      return node.types ?? (node.enumValues ? node.enumValues.map((value) => String(value)) : ['any']);
    });
  }

  private killCandidate(candidate: CandidateRuntime, violation: ConstraintViolation): void {
    candidate.alive = false;
    candidate.rejection = violation;
  }

  private exhaustionViolation(
    value: ValueRuntime,
    offset: number,
    byte: number | null,
    segments: PathSegment[],
  ): ConstraintViolation | null {
    if (value.candidates.some((candidate) => candidate.alive)) return null;

    if (
      value.candidates.length === 1 &&
      value.candidates[0].choices.length === 0 &&
      value.candidates[0].rejection
    ) {
      return value.candidates[0].rejection;
    }

    const rejectedBranches = value.candidates.map((candidate, index) => ({
      index,
      choices: candidate.choices,
      code: candidate.rejection?.code ?? ViolationCode.UnionBranchesExhausted,
      message: candidate.rejection?.message ?? '候选分支与当前前缀不兼容',
      offset: candidate.rejection?.offset ?? offset,
    }));

    return createViolation({
      code: ViolationCode.UnionBranchesExhausted,
      message: `联合约束的全部 ${value.candidates.length} 个候选分支均已在前缀字节 ${offset + 1} 处被淘汰`,
      offset,
      byte,
      segments,
      rule: 'oneOf/anyOf',
      expected: '至少一个仍可兼容的联合分支',
      actual: 'all branches rejected',
      rejectedBranches,
    });
  }

  private processScalarByte(
    byte: number,
    offset: number,
    context: ScalarContext,
  ): ByteDecision {
    const { value, token, frame } = context;
    const segments = frame ? this.childSegments(frame) : [];

    if (token.kind === 'string') {
      return this.processStringValue(value, token, byte, offset, segments, frame);
    }

    if (this.isScalarTerminator(byte)) {
      return this.terminateScalar(value, token, byte, offset, segments, frame);
    }

    if (token.kind === 'literal') {
      const decision = this.processLiteralValue(value, token, byte, offset, segments);
      if (frame && decision.accepted) {
        const reconciliation = this.reconcileChildParents(value, frame, offset, byte, segments);
        if (reconciliation) return this.fail(reconciliation);
      }
      return decision;
    }
    const decision = this.processNumberValue(value, token, byte, offset, segments);
    if (frame && decision.accepted) {
      const reconciliation = this.reconcileChildParents(value, frame, offset, byte, segments);
      if (reconciliation) return this.fail(reconciliation);
    }
    return decision;
  }

  private childSegments(frame: ContainerFrame): PathSegment[] {
    if (frame.kind === 'object' && frame.pendingKey !== null) {
      return [...frame.segments, frame.pendingKey];
    }
    if (frame.kind === 'array' && frame.currentIndex !== null) {
      return [...frame.segments, frame.currentIndex];
    }
    return [...frame.segments];
  }

  private isScalarTerminator(byte: number): boolean {
    return isWhitespaceByte(byte) || byte === 0x2c || byte === 0x5d || byte === 0x7d;
  }

  private terminateScalar(
    value: ValueRuntime,
    token: LiteralTokenState | NumberTokenState,
    byte: number,
    offset: number,
    segments: PathSegment[],
    frame: ContainerFrame | null,
  ): ByteDecision {
    const violation =
      token.kind === 'number'
        ? this.finalizeNumber(value, token, offset, segments)
        : this.finalizeLiteral(value, token, offset, segments);
    if (violation) return this.fail(violation);

    value.completed = true;
    value.valid = value.candidates.some((candidate) => candidate.alive);
    value.token = null;

    if (frame) {
      const reconciliation = this.reconcileChildParents(value, frame, offset, byte, segments);
      if (reconciliation) return this.fail(reconciliation);
      this.completeChild(frame, value);
      return this.processFrameByte(frame, byte, offset);
    }

    if (isWhitespaceByte(byte)) {
      this.state.status = 'complete';
      return this.accept(offset, 'root-trailing-whitespace', []);
    }
    return this.fail(
      createViolation({
        code: ViolationCode.TrailingContent,
        message: '根标量值结束后出现额外 JSON 分隔字节',
        offset,
        byte,
        segments: [],
        rule: 'single-json-document',
      }),
    );
  }

  private completeChild(frame: ContainerFrame, value: ValueRuntime): void {
    if (frame.child === value) frame.child = null;
    frame.mode = frame.kind === 'object' ? 'objectAfterValue' : 'arrayAfterValue';
  }

  private stepStringLex(
    lex: StringLexState,
    byte: number,
    offset: number,
    segments: PathSegment[],
  ): StringStep {
    if (lex.mode === 'unicode') {
      if (!isHexDigit(byte)) {
        return {
          closed: false,
          violation: syntaxViolation(offset, byte, 'Invalid Unicode escape hex digit', segments),
        };
      }
      lex.unicodeHex += String.fromCharCode(byte);
      if (lex.unicodeHex.length === 4) {
        const unit = Number.parseInt(lex.unicodeHex, 16);
        lex.mode = 'text';
        lex.unicodeHex = '';
        if (unit >= 0xd800 && unit <= 0xdbff) {
          lex.pendingHighSurrogate = unit;
          lex.text += String.fromCharCode(unit);
        } else if (unit >= 0xdc00 && unit <= 0xdfff && lex.pendingHighSurrogate !== null) {
          lex.text += String.fromCharCode(unit);
          lex.codePoints += 1;
          lex.pendingHighSurrogate = null;
        } else {
          lex.text += String.fromCharCode(unit);
          lex.codePoints += 1;
          lex.pendingHighSurrogate = null;
        }
      }
      return { closed: false, violation: null };
    }

    if (lex.mode === 'escape') {
      let escaped: string | null = null;
      switch (byte) {
        case 0x22: escaped = '"'; break;
        case 0x5c: escaped = '\\'; break;
        case 0x2f: escaped = '/'; break;
        case 0x62: escaped = '\b'; break;
        case 0x66: escaped = '\f'; break;
        case 0x6e: escaped = '\n'; break;
        case 0x72: escaped = '\r'; break;
        case 0x74: escaped = '\t'; break;
        case 0x75:
          lex.mode = 'unicode';
          lex.unicodeHex = '';
          return { closed: false, violation: null };
        default:
          return {
            closed: false,
            violation: syntaxViolation(offset, byte, 'Invalid JSON string escape', segments),
          };
      }
      lex.text += escaped;
      lex.codePoints += 1;
      lex.mode = 'text';
      return { closed: false, violation: null };
    }

    if (byte === 0x5c) {
      lex.mode = 'escape';
      return { closed: false, violation: null };
    }
    if (byte === 0x22) return { closed: true, violation: null };
    if (byte < 0x20) {
      return {
        closed: false,
        violation: syntaxViolation(offset, byte, 'Unescaped control character in JSON string', segments),
      };
    }

    if (byte < 0x80) {
      lex.text += String.fromCharCode(byte);
      lex.codePoints += 1;
      return { closed: false, violation: null };
    }

    if (lex.utf8Remaining > 0) {
      if (byte < 0x80 || byte > 0xbf) {
        return {
          closed: false,
          violation: syntaxViolation(offset, byte, 'Invalid UTF-8 continuation byte', segments),
        };
      }
      lex.utf8Buffer.push(byte);
      lex.utf8Remaining -= 1;
      if (lex.utf8Remaining !== 0) return { closed: false, violation: null };

      const bytes = lex.utf8Buffer;
      let codePoint = 0;
      if (bytes.length === 2) {
        codePoint = ((bytes[0] & 0x1f) << 6) | (bytes[1] & 0x3f);
        if (codePoint < 0x80) return this.invalidUtf8(offset, byte, segments);
      } else if (bytes.length === 3) {
        codePoint = ((bytes[0] & 0x0f) << 12) | ((bytes[1] & 0x3f) << 6) | (bytes[2] & 0x3f);
        if (
          codePoint < 0x800 ||
          codePoint >= 0xd800 && codePoint <= 0xdfff ||
          (bytes[0] === 0xe0 && bytes[1] < 0xa0)
        ) {
          return this.invalidUtf8(offset, byte, segments);
        }
      } else {
        codePoint =
          ((bytes[0] & 0x07) << 18) |
          ((bytes[1] & 0x3f) << 12) |
          ((bytes[2] & 0x3f) << 6) |
          (bytes[3] & 0x3f);
        if (
          codePoint < 0x10000 ||
          codePoint > 0x10ffff ||
          (bytes[0] === 0xf0 && bytes[1] < 0x90) ||
          (bytes[0] === 0xf4 && bytes[1] > 0x8f)
        ) {
          return this.invalidUtf8(offset, byte, segments);
        }
      }
      lex.text += String.fromCodePoint(codePoint);
      lex.codePoints += 1;
      lex.utf8Buffer = [];
      lex.utf8Lead = 0;
      return { closed: false, violation: null };
    }

    let remaining = 0;
    let leadValue = 0;
    if (byte >= 0xc2 && byte <= 0xdf) {
      remaining = 1;
      leadValue = byte & 0x1f;
    } else if (byte >= 0xe0 && byte <= 0xef) {
      remaining = 2;
      leadValue = byte & 0x0f;
    } else if (byte >= 0xf0 && byte <= 0xf4) {
      remaining = 3;
      leadValue = byte & 0x07;
    } else {
      return this.invalidUtf8(offset, byte, segments);
    }
    lex.utf8Lead = byte;
    lex.utf8Remaining = remaining;
    lex.utf8Buffer = [byte];
    void leadValue;
    return { closed: false, violation: null };
  }

  private invalidUtf8(offset: number, byte: number, segments: PathSegment[]): StringStep {
    return {
      closed: false,
      violation: syntaxViolation(offset, byte, 'Invalid UTF-8 encoded string byte sequence', segments),
    };
  }

  private processStringValue(
    value: ValueRuntime,
    lex: StringLexState,
    byte: number,
    offset: number,
    segments: PathSegment[],
    frame: ContainerFrame | null,
  ): ByteDecision {
    const step = this.stepStringLex(lex, byte, offset, segments);
    if (step.violation) return this.fail(step.violation);

    if (!step.closed) {
      const violation = this.updateStringCandidates(value, lex, offset, byte, segments);
      if (violation) return this.fail(violation);
      if (frame) {
        const reconciliation = this.reconcileChildParents(value, frame, offset, byte, segments);
        if (reconciliation) return this.fail(reconciliation);
      }
      return this.accept(offset, 'string-content', segments);
    }

    const violation = this.finalizeString(value, lex, offset, segments);
    if (violation) return this.fail(violation);

    value.completed = true;
    value.valid = value.candidates.some((candidate) => candidate.alive);
    value.token = null;
    if (frame) {
      const reconciliation = this.reconcileChildParents(value, frame, offset, 0x22, segments);
      if (reconciliation) return this.fail(reconciliation);
      this.completeChild(frame, value);
      return this.accept(offset, 'string-closed', segments);
    }
    this.state.status = 'complete';
    return this.accept(offset, 'root-string-closed', segments);
  }

  private updateStringCandidates(
    value: ValueRuntime,
    lex: StringLexState,
    offset: number,
    byte: number,
    segments: PathSegment[],
  ): ConstraintViolation | null {
    for (const candidate of value.candidates) {
      if (!candidate.alive) continue;
      const node = this.compiler.get(candidate.schemaId);

      const expectedStrings: string[] = [];
      if (node.constValue !== undefined && typeof node.constValue === 'string') {
        expectedStrings.push(node.constValue);
      }
      node.enumValues?.forEach((enumValue) => {
        if (typeof enumValue === 'string') expectedStrings.push(enumValue);
      });

      if (
        expectedStrings.length > 0 &&
        !expectedStrings.some((expected) => expected.startsWith(lex.text))
      ) {
        this.killCandidate(
          candidate,
          createViolation({
            code: ViolationCode.EnumMismatch,
            message: `字符串前缀 ${JSON.stringify(lex.text)} 不匹配任何枚举常量前缀`,
            offset,
            byte,
            segments,
            rule: 'enum',
            expected: expectedStrings,
            actual: lex.text,
          }),
        );
        continue;
      }

      if (node.string?.maxLength !== null && node.string?.maxLength !== undefined) {
        if (lex.codePoints > node.string.maxLength) {
          this.killCandidate(
            candidate,
            createViolation({
              code: ViolationCode.StringMaxLength,
              message: `字符串长度 ${lex.codePoints} 超过 maxLength=${node.string.maxLength}`,
              offset,
              byte,
              segments,
              rule: 'maxLength',
              expected: { maxLength: node.string.maxLength },
              actual: lex.codePoints,
            }),
          );
        }
      }
    }
    return this.exhaustionViolation(value, offset, byte, segments);
  }

  private finalizeString(
    value: ValueRuntime,
    lex: StringLexState,
    offset: number,
    segments: PathSegment[],
  ): ConstraintViolation | null {
    for (const candidate of value.candidates) {
      if (!candidate.alive) continue;
      const node = this.compiler.get(candidate.schemaId);

      if (node.constValue !== undefined && node.constValue !== lex.text) {
        this.killCandidate(
          candidate,
          createViolation({
            code: ViolationCode.ConstMismatch,
            message: `字符串值 ${JSON.stringify(lex.text)} 不等于常量 ${JSON.stringify(node.constValue)}`,
            offset,
            byte: 0x22,
            segments,
            rule: 'const',
            expected: node.constValue,
            actual: lex.text,
          }),
        );
      }

      if (node.enumValues && !node.enumValues.some((enumValue) => enumValue === lex.text)) {
        this.killCandidate(
          candidate,
          createViolation({
            code: ViolationCode.EnumMismatch,
            message: `字符串值 ${JSON.stringify(lex.text)} 不在枚举常量集合中`,
            offset,
            byte: 0x22,
            segments,
            rule: 'enum',
            expected: node.enumValues,
            actual: lex.text,
          }),
        );
      }

      if (node.string?.minLength !== null && node.string?.minLength !== undefined) {
        if (lex.codePoints < node.string.minLength) {
          this.killCandidate(
            candidate,
            createViolation({
              code: ViolationCode.StringMinLength,
              message: `字符串长度 ${lex.codePoints} 小于 minLength=${node.string.minLength}`,
              offset,
              byte: 0x22,
              segments,
              rule: 'minLength',
              expected: { minLength: node.string.minLength },
              actual: lex.codePoints,
            }),
          );
        }
      }

      if (node.string?.maxLength !== null && node.string?.maxLength !== undefined) {
        if (lex.codePoints > node.string.maxLength) {
          this.killCandidate(
            candidate,
            createViolation({
              code: ViolationCode.StringMaxLength,
              message: `字符串长度 ${lex.codePoints} 超过 maxLength=${node.string.maxLength}`,
              offset,
              byte: 0x22,
              segments,
              rule: 'maxLength',
              expected: { maxLength: node.string.maxLength },
              actual: lex.codePoints,
            }),
          );
        }
      }
    }

    const unionViolation = this.finalizeUnion(value, offset, segments, 0x22);
    if (unionViolation) return unionViolation;
    return this.exhaustionViolation(value, offset, 0x22, segments);
  }

  private processLiteralValue(
    value: ValueRuntime,
    token: LiteralTokenState,
    byte: number,
    offset: number,
    segments: PathSegment[],
  ): ByteDecision {
    const expectedChar = token.expected[token.raw.length];
    if (expectedChar === undefined || byte !== expectedChar.charCodeAt(0)) {
      return this.fail(
        syntaxViolation(
          offset,
          byte,
          `Invalid literal prefix; expected "${token.expected}"`,
          segments,
        ),
      );
    }
    token.raw += String.fromCharCode(byte);
    const violation = this.updateLiteralCandidates(value, token, offset, byte, segments);
    if (violation) return this.fail(violation);
    return this.accept(offset, 'literal-content', segments);
  }

  private updateLiteralCandidates(
    value: ValueRuntime,
    token: LiteralTokenState,
    offset: number,
    byte: number,
    segments: PathSegment[],
  ): ConstraintViolation | null {
    const kind = token.expected === 'null' ? 'null' : 'boolean';
    for (const candidate of value.candidates) {
      if (!candidate.alive) continue;
      const node = this.compiler.get(candidate.schemaId);
      const expectedLiterals: string[] = [];
      if (node.constValue !== undefined) {
        if (
          (kind === 'boolean' && typeof node.constValue === 'boolean') ||
          (kind === 'null' && node.constValue === null)
        ) {
          expectedLiterals.push(jsonLiteralPrefix(node.constValue));
        }
      }
      node.enumValues?.forEach((enumValue) => {
        if (
          (kind === 'boolean' && typeof enumValue === 'boolean') ||
          (kind === 'null' && enumValue === null)
        ) {
          expectedLiterals.push(jsonLiteralPrefix(enumValue));
        }
      });

      if (
        expectedLiterals.length > 0 &&
        !expectedLiterals.some((expected) => expected.startsWith(token.raw))
      ) {
        this.killCandidate(
          candidate,
          createViolation({
            code: ViolationCode.EnumMismatch,
            message: `字面量前缀 "${token.raw}" 不匹配枚举常量 ${expectedLiterals.join(' / ')}`,
            offset,
            byte,
            segments,
            rule: 'enum',
            expected: expectedLiterals,
            actual: token.raw,
          }),
        );
      }
    }
    return this.exhaustionViolation(value, offset, byte, segments);
  }

  private finalizeLiteral(
    value: ValueRuntime,
    token: LiteralTokenState,
    offset: number,
    segments: PathSegment[],
  ): ConstraintViolation | null {
    if (token.raw.length !== token.expected.length) {
      const lastOffset = token.startOffset + token.raw.length - 1;
      return syntaxViolation(lastOffset, token.raw.charCodeAt(token.raw.length - 1), 'Incomplete literal', segments);
    }

    const parsed: boolean | null =
      token.expected === 'true' ? true : token.expected === 'false' ? false : null;
    for (const candidate of value.candidates) {
      if (!candidate.alive) continue;
      const node = this.compiler.get(candidate.schemaId);
      if (node.constValue !== undefined && node.constValue !== parsed) {
        this.killCandidate(
          candidate,
          createViolation({
            code: ViolationCode.ConstMismatch,
            message: `字面量 ${token.raw} 不等于常量 ${String(node.constValue)}`,
            offset,
            byte: token.raw.charCodeAt(token.raw.length - 1),
            segments,
            rule: 'const',
            expected: node.constValue,
            actual: parsed,
          }),
        );
      }
      if (node.enumValues && !node.enumValues.some((enumValue) => enumValue === parsed)) {
        this.killCandidate(
          candidate,
          createViolation({
            code: ViolationCode.EnumMismatch,
            message: `字面量 ${token.raw} 不在枚举常量集合中`,
            offset,
            byte: token.raw.charCodeAt(token.raw.length - 1),
            segments,
            rule: 'enum',
            expected: node.enumValues,
            actual: parsed,
          }),
        );
      }
    }

    const lastByte = token.raw.charCodeAt(token.raw.length - 1);
    const unionViolation = this.finalizeUnion(value, offset, segments, lastByte);
    if (unionViolation) return unionViolation;
    return this.exhaustionViolation(value, offset, null, segments);
  }

  private createNumberToken(byte: number, startOffset: number): NumberTokenState {
    if (byte === 0x2d) {
      return {
        kind: 'number', startOffset, raw: '-', stage: 'minus', sign: -1,
        intDigits: '', fracDigits: '', expSign: 1, expDigits: '', complete: false,
      };
    }
    if (byte === 0x30) {
      return {
        kind: 'number', startOffset, raw: '0', stage: 'zero', sign: 1,
        intDigits: '0', fracDigits: '', expSign: 1, expDigits: '', complete: true,
      };
    }
    return {
      kind: 'number', startOffset, raw: String.fromCharCode(byte), stage: 'digits', sign: 1,
      intDigits: String.fromCharCode(byte), fracDigits: '', expSign: 1, expDigits: '', complete: true,
    };
  }

  private processNumberValue(
    value: ValueRuntime,
    token: NumberTokenState,
    byte: number,
    offset: number,
    segments: PathSegment[],
  ): ByteDecision {
    const syntaxError = this.stepNumberLex(token, byte, offset, segments);
    if (syntaxError) return this.fail(syntaxError);
    const violation = this.updateNumberCandidates(value, token, offset, byte, segments);
    if (violation) return this.fail(violation);
    return this.accept(offset, 'number-content', segments);
  }

  private stepNumberLex(
    token: NumberTokenState,
    byte: number,
    offset: number,
    segments: PathSegment[],
  ): ConstraintViolation | null {
    const digit = byte >= 0x30 && byte <= 0x39 ? byte - 0x30 : null;
    const append = () => {
      token.raw += String.fromCharCode(byte);
    };
    const invalid = (message: string) => syntaxViolation(offset, byte, message, segments);

    switch (token.stage) {
      case 'minus':
        if (digit === 0) {
          token.stage = 'zero';
          token.intDigits = '0';
          token.complete = true;
          append();
          return null;
        }
        if (digit !== null) {
          token.stage = 'digits';
          token.intDigits = String(digit);
          token.complete = true;
          append();
          return null;
        }
        return invalid('Expected digit after number minus sign');

      case 'zero':
      case 'digits':
        if (digit !== null) {
          if (token.stage === 'zero') return invalid('Leading zero in JSON number must be followed by ".", "e", or a delimiter');
          token.intDigits += String(digit);
          token.stage = 'digits';
          token.complete = true;
          append();
          return null;
        }
        if (byte === 0x2e) {
          token.stage = 'dot';
          token.complete = false;
          append();
          return null;
        }
        if (byte === 0x65 || byte === 0x45) {
          token.stage = 'e';
          token.complete = false;
          append();
          return null;
        }
        return invalid('Unexpected byte in integer number part');

      case 'dot':
        if (digit !== null) {
          token.fracDigits = String(digit);
          token.stage = 'fraction';
          token.complete = true;
          append();
          return null;
        }
        return invalid('Expected fraction digit after decimal point');

      case 'fraction':
        if (digit !== null) {
          token.fracDigits += String(digit);
          token.complete = true;
          append();
          return null;
        }
        if (byte === 0x65 || byte === 0x45) {
          token.stage = 'e';
          token.complete = false;
          append();
          return null;
        }
        return invalid('Unexpected byte in fraction number part');

      case 'e':
        if (byte === 0x2b) {
          token.expSign = 1;
          token.stage = 'expSign';
          append();
          return null;
        }
        if (byte === 0x2d) {
          token.expSign = -1;
          token.stage = 'expSign';
          append();
          return null;
        }
        if (digit !== null) {
          token.expDigits = String(digit);
          token.stage = 'expDigits';
          token.complete = true;
          append();
          return null;
        }
        return invalid('Expected exponent sign or digit after "e"');

      case 'expSign':
        if (digit !== null) {
          token.expDigits = String(digit);
          token.stage = 'expDigits';
          token.complete = true;
          append();
          return null;
        }
        return invalid('Expected exponent digit after exponent sign');

      case 'expDigits':
        if (digit !== null) {
          token.expDigits += String(digit);
          token.complete = true;
          append();
          return null;
        }
        return invalid('Unexpected byte in exponent number part');
    }
  }

  private updateNumberCandidates(
    value: ValueRuntime,
    token: NumberTokenState,
    offset: number,
    byte: number,
    segments: PathSegment[],
  ): ConstraintViolation | null {
    for (const candidate of value.candidates) {
      if (!candidate.alive) continue;
      const node = this.compiler.get(candidate.schemaId);

      if (node.number) {
        const prefixStatus =
          token.stage === 'zero' || token.stage === 'digits'
            ? integerDigitPrefixStatus(token, node.number)
            : numberStagePrefixStatus(token, node.number);
        if (prefixStatus.possible) continue;
        const bounds = getNumericBounds(node.number);
        const reason = prefixStatus.reason;
        this.killCandidate(
          candidate,
          createViolation({
            code:
              reason === 'maximum'
                ? ViolationCode.NumberMaximum
                : reason === 'minimum'
                  ? ViolationCode.NumberMinimum
                  : ViolationCode.NumberPrefixOutOfRange,
            message:
              reason === 'maximum'
                ? `数值前缀 "${token.raw}" 已使任何补数字结果越过 maximum 上界`
                : reason === 'minimum'
                  ? `数值前缀 "${token.raw}" 已使任何补数字结果无法达到 minimum 下界`
                  : `数值前缀 "${token.raw}" 无论后续追加何种数字都无法落入 Schema 区间`,
            offset,
            byte,
            segments,
            rule: `numeric-prefix-${reason}`,
            expected: {
              minimum: bounds.minimum,
              maximum: bounds.maximum,
              exclusiveMinimum: bounds.exclusiveMinimum,
              exclusiveMaximum: bounds.exclusiveMaximum,
            },
            actual: token.raw,
          }),
        );
      }
    }
    return this.exhaustionViolation(value, offset, byte, segments);
  }

  private finalizeNumber(
    value: ValueRuntime,
    token: NumberTokenState,
    offset: number,
    segments: PathSegment[],
  ): ConstraintViolation | null {
    const lastOffset = token.startOffset + token.raw.length - 1;
    const lastByte = token.raw.charCodeAt(token.raw.length - 1);
    if (!token.complete) {
      return syntaxViolation(lastOffset, lastByte, 'Incomplete JSON number', segments);
    }

    const parsed = Number(token.raw);
    if (!Number.isFinite(parsed)) {
      return createViolation({
        code: ViolationCode.SyntaxError,
        message: `Number token "${token.raw}" is not representable as a finite JSON number`,
        offset: lastOffset,
        byte: lastByte,
        segments,
        rule: 'number',
      });
    }

    for (const candidate of value.candidates) {
      if (!candidate.alive) continue;
      const node = this.compiler.get(candidate.schemaId);

      if (node.number && !numericValueSatisfies(parsed, node.number)) {
        const bounds = getNumericBounds(node.number);
        const belowMinimum =
          bounds.minimum !== null &&
          (bounds.exclusiveMinimum ? parsed <= bounds.minimum : parsed < bounds.minimum);
        const aboveMaximum =
          bounds.maximum !== null &&
          (bounds.exclusiveMaximum ? parsed >= bounds.maximum : parsed > bounds.maximum);
        this.killCandidate(
          candidate,
          createViolation({
            code: belowMinimum
              ? ViolationCode.NumberMinimum
              : aboveMaximum
                ? ViolationCode.NumberMaximum
                : ViolationCode.NumberPrefixOutOfRange,
            message: `数值 ${token.raw}（${parsed}）违反数值区间约束`,
            offset: lastOffset,
            byte: lastByte,
            segments,
            rule: belowMinimum ? 'minimum' : aboveMaximum ? 'maximum' : 'numeric-range',
            expected: {
              minimum: bounds.minimum,
              maximum: bounds.maximum,
              exclusiveMinimum: bounds.exclusiveMinimum,
              exclusiveMaximum: bounds.exclusiveMaximum,
              integer: node.number.integer,
            },
            actual: parsed,
          }),
        );
      }

      if (
        node.constValue !== undefined &&
        typeof node.constValue === 'number' &&
        node.constValue !== parsed
      ) {
        this.killCandidate(
          candidate,
          createViolation({
            code: ViolationCode.ConstMismatch,
            message: `数值 ${token.raw} 不等于常量 ${node.constValue}`,
            offset: lastOffset,
            byte: lastByte,
            segments,
            rule: 'const',
            expected: node.constValue,
            actual: parsed,
          }),
        );
      }

      if (node.enumValues && !node.enumValues.some((enumValue) => typeof enumValue === 'number' && enumValue === parsed)) {
        this.killCandidate(
          candidate,
          createViolation({
            code: ViolationCode.EnumMismatch,
            message: `数值 ${token.raw} 不在枚举常量集合中`,
            offset: lastOffset,
            byte: lastByte,
            segments,
            rule: 'enum',
            expected: node.enumValues,
            actual: parsed,
          }),
        );
      }
    }

    const unionViolation = this.finalizeUnion(value, offset, segments, lastByte);
    if (unionViolation) return unionViolation;
    return this.exhaustionViolation(value, offset, lastByte, segments);
  }

  private finalizeUnion(
    value: ValueRuntime,
    offset: number,
    segments: PathSegment[],
    byte: number | null,
  ): ConstraintViolation | null {
    const groups = new Map<number, { kind: 'oneOf' | 'anyOf'; branches: Map<number, CandidateRuntime[]> }>();

    for (const candidate of value.candidates) {
      if (!candidate.alive) continue;
      for (const choice of candidate.choices) {
        const unionNode = this.compiler.get(choice.unionId);
        if (!unionNode.union) continue;
        let group = groups.get(choice.unionId);
        if (!group) {
          group = { kind: unionNode.union.kind, branches: new Map() };
          groups.set(choice.unionId, group);
        }
        const branchCandidates = group.branches.get(choice.branchIndex) ?? [];
        branchCandidates.push(candidate);
        group.branches.set(choice.branchIndex, branchCandidates);
      }
    }

    for (const [unionId, group] of groups) {
      const branchIndexes = [...group.branches.keys()];
      if (group.kind === 'oneOf' && branchIndexes.length > 1) {
        return createViolation({
          code: ViolationCode.OneOfMultipleBranches,
          message: `oneOf 联合在字节 ${offset + 1} 同时兼容 ${branchIndexes.length} 个分支（索引 ${branchIndexes.join(', ')}），违反排他性`,
          offset,
          byte,
          segments,
          rule: 'oneOf',
          expected: { exactlyOneBranch: unionId },
          actual: branchIndexes,
          rejectedBranches: branchIndexes.map((index) => ({
            index,
            choices: [],
            code: ViolationCode.OneOfMultipleBranches,
            message: `branch ${index} remains compatible`,
            offset,
          })),
        });
      }
      if (branchIndexes.length === 0) {
        return createViolation({
          code: ViolationCode.UnionBranchesExhausted,
          message: `联合约束 ${unionId} 的全部分支均已淘汰`,
          offset,
          byte,
          segments,
          rule: group.kind,
        });
      }
    }
    return null;
  }

  private closeContainer(frame: ContainerFrame, byte: number, offset: number): ByteDecision {
    if (
      frame.kind === 'object' &&
      frame.mode === 'objectExpectKey' &&
      frame.afterComma
    ) {
      return this.fail(
        syntaxViolation(offset, byte, 'Trailing comma is not allowed before object closing "}"', frame.segments),
      );
    }
    if (
      frame.kind === 'array' &&
      frame.mode === 'arrayExpectValue' &&
      frame.afterComma
    ) {
      return this.fail(
        syntaxViolation(offset, byte, 'Trailing comma is not allowed before array closing "]"', frame.segments),
      );
    }

    const value = frame.value;
    const segments = frame.segments;

    if (frame.kind === 'object') {
      for (const candidate of value.candidates) {
        if (!candidate.alive) continue;
        const object = this.compiler.get(candidate.schemaId).object;
        if (!object) continue;
        const seen = candidate.object?.seen ?? {};
        for (const requiredKey of object.required) {
          if (seen[requiredKey]) continue;
          this.killCandidate(
            candidate,
            createViolation({
              code: ViolationCode.RequiredPropertyMissing,
              message: `对象在闭合时仍缺少必选键 "${requiredKey}"`,
              offset,
              byte,
              segments: [...segments, requiredKey],
              rule: 'required',
              expected: object.required,
              actual: Object.keys(seen),
            }),
          );
        }
      }
    } else {
      for (const candidate of value.candidates) {
        if (!candidate.alive) continue;
        const array = this.compiler.get(candidate.schemaId).array;
        if (!array || array.minItems === null) continue;
        const count = candidate.array?.count ?? frame.elementCount;
        if (count < array.minItems) {
          this.killCandidate(
            candidate,
            createViolation({
              code: ViolationCode.ArrayMinItems,
              message: `数组闭合时元素数 ${count} 小于 minItems=${array.minItems}`,
              offset,
              byte,
              segments,
              rule: 'minItems',
              expected: { minItems: array.minItems },
              actual: count,
            }),
          );
        }
      }
    }

    const unionViolation = this.finalizeUnion(value, offset, segments, byte);
    if (unionViolation) return this.fail(unionViolation);
    const exhausted = this.exhaustionViolation(value, offset, byte, segments);
    if (exhausted) return this.fail(exhausted);

    value.completed = true;
    value.valid = value.candidates.some((candidate) => candidate.alive);
    this.state.stack.pop();

    if (this.state.stack.length === 0) {
      this.state.status = 'complete';
      return this.accept(offset, `${frame.kind}-close`, segments);
    }

    const parent = this.currentFrame() as ContainerFrame;
    const parentSegments = this.childSegments(parent);
    const reconciliation = this.reconcileChildParents(
      value,
      parent,
      offset,
      byte,
      parentSegments,
    );
    if (reconciliation) return this.fail(reconciliation);
    if (parent.child === value) parent.child = null;
    parent.mode = parent.kind === 'object' ? 'objectAfterValue' : 'arrayAfterValue';
    return this.accept(offset, `${frame.kind}-close`, segments);
  }

  private completeEndOfInput(): void {
    const frame = this.currentFrame();
    if (frame) {
      this.fail(
        createViolation({
          code: ViolationCode.UnexpectedEnd,
          message: '字节流在 JSON 容器或值尚未闭合时结束',
          offset: Math.max(0, this.state.offset),
          byte: null,
          segments: this.currentSegments(),
          rule: 'eof',
          atEnd: true,
        }),
      );
      return;
    }

    const root = this.state.root;
    if (root?.token) {
      const token = root.token;
      let violation: ConstraintViolation | null = null;
      if (token.kind === 'string') {
        violation = createViolation({
          code: ViolationCode.UnexpectedEnd,
          message: '字符串在闭合引号之前结束',
          offset: Math.max(0, this.state.offset),
          byte: null,
          segments: [],
          rule: 'string-termination',
          atEnd: true,
        });
      } else if (token.kind === 'number') {
        violation = this.finalizeNumber(root, token, this.state.offset, []);
      } else {
        violation = this.finalizeLiteral(root, token, this.state.offset, []);
      }
      if (violation) {
        this.fail(violation);
        return;
      }
      root.completed = true;
      root.valid = root.candidates.some((candidate) => candidate.alive);
      root.token = null;
      this.state.status = 'complete';
      return;
    }

    if (root && !root.completed) {
      this.fail(
        createViolation({
          code: ViolationCode.UnexpectedEnd,
          message: '字节流在根值开始前结束',
          offset: Math.max(0, this.state.offset),
          byte: null,
          segments: [],
          rule: 'eof',
          atEnd: true,
        }),
      );
    }
  }
}

export function createIncrementalValidator(
  schema: Parameters<SchemaCompiler['compile']>[0],
  options?: MachineOptions,
): IncrementalConstraintStateMachine {
  return new IncrementalConstraintStateMachine(schema, options);
}

export function validateBytes(
  schema: Parameters<SchemaCompiler['compile']>[0],
  bytes: ByteInput,
  options?: MachineOptions,
): ValidationResult {
  return IncrementalConstraintStateMachine.validate(schema, bytes, options);
}
