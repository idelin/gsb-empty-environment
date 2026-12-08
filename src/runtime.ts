import type { UnionChoice } from './types.ts';
import type { ConstraintViolation } from './types.ts';
import type { PathSegment } from './errors.ts';

export interface ObjectProgress {
  seen: Record<string, true>;
}

export interface ArrayProgress {
  count: number;
}

export interface CandidateRuntime {
  id: number;
  schemaId: number;
  guardIds: number[];
  choices: UnionChoice[];
  parentCandidateId: number | null;
  alive: boolean;
  rejection: ConstraintViolation | null;
  object: ObjectProgress | null;
  array: ArrayProgress | null;
}

export interface StringLexState {
  startOffset: number;
  text: string;
  codePoints: number;
  mode: 'text' | 'escape' | 'unicode';
  unicodeHex: string;
  pendingHighSurrogate: number | null;
  utf8Remaining: number;
  utf8Lead: number;
  utf8Buffer: number[];
}

export interface LiteralTokenState {
  kind: 'literal';
  startOffset: number;
  expected: 'true' | 'false' | 'null';
  raw: string;
}

export interface NumberTokenState {
  kind: 'number';
  startOffset: number;
  raw: string;
  stage:
    | 'minus'
    | 'zero'
    | 'digits'
    | 'dot'
    | 'fraction'
    | 'e'
    | 'expSign'
    | 'expDigits';
  sign: 1 | -1;
  intDigits: string;
  fracDigits: string;
  expSign: 1 | -1;
  expDigits: string;
  complete: boolean;
}

export type ScalarTokenState =
  | ({ kind: 'string'; startOffset: number } & StringLexState)
  | LiteralTokenState
  | NumberTokenState;

export interface ValueRuntime {
  id: number;
  candidates: CandidateRuntime[];
  token: ScalarTokenState | null;
  frameIndex: number | null;
  completed: boolean;
  valid: boolean;
}

export type FrameMode =
  | 'objectExpectKey'
  | 'objectExpectColon'
  | 'objectExpectValue'
  | 'objectAfterValue'
  | 'arrayExpectValue'
  | 'arrayAfterValue';

export interface ContainerFrame {
  id: number;
  kind: 'object' | 'array';
  mode: FrameMode;
  segments: PathSegment[];
  value: ValueRuntime;
  child: ValueRuntime | null;
  key: StringLexState | null;
  pendingKey: string | null;
  pendingKeyOffset: number | null;
  currentIndex: number | null;
  afterComma: boolean;
  elementCount: number;
}

export type MachineStatus = 'running' | 'rejected' | 'complete';

export interface MachineState {
  offset: number;
  status: MachineStatus;
  violation: ConstraintViolation | null;
  stack: ContainerFrame[];
  root: ValueRuntime | null;
  nextId: number;
  lastDecision: import('./types.ts').ByteDecision | null;
  finished: boolean;
}

export function createStringLexState(startOffset: number): StringLexState {
  return {
    startOffset,
    text: '',
    codePoints: 0,
    mode: 'text',
    unicodeHex: '',
    pendingHighSurrogate: null,
    utf8Remaining: 0,
    utf8Lead: 0,
    utf8Buffer: [],
  };
}
