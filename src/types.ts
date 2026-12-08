export type ByteInput = Uint8Array | readonly number[] | ArrayLike<number>;

export type JsonScalar = string | number | boolean | null;

export type SchemaTypeName =
  | 'string'
  | 'number'
  | 'integer'
  | 'boolean'
  | 'object'
  | 'array'
  | 'null';

export interface UnionChoice {
  unionId: number;
  branchIndex: number;
}

export interface SchemaDefinition {
  type?: SchemaTypeName | readonly SchemaTypeName[];
  const?: JsonScalar;
  enum?: readonly JsonScalar[];
  properties?: Readonly<Record<string, SchemaDefinition>>;
  required?: readonly string[];
  additionalProperties?: boolean | SchemaDefinition;
  allowedProperties?: readonly string[];
  forbiddenProperties?: readonly string[];
  items?: SchemaDefinition | readonly SchemaDefinition[];
  prefixItems?: readonly SchemaDefinition[];
  additionalItems?: boolean | SchemaDefinition;
  minItems?: number;
  maxItems?: number;
  minLength?: number;
  maxLength?: number;
  minimum?: number;
  maximum?: number;
  exclusiveMinimum?: number | boolean;
  exclusiveMaximum?: number | boolean;
  multipleOf?: number;
  oneOf?: readonly SchemaDefinition[];
  anyOf?: readonly SchemaDefinition[];
  allOf?: readonly SchemaDefinition[];
  description?: string;
  [keyword: string]: unknown;
}

export const ViolationCode = {
  SyntaxError: 'SYNTAX_ERROR',
  UnexpectedEnd: 'UNEXPECTED_END',
  TrailingContent: 'TRAILING_CONTENT',
  TypeMismatch: 'TYPE_MISMATCH',
  RequiredPropertyMissing: 'REQUIRED_PROPERTY_MISSING',
  AdditionalPropertyNotAllowed: 'ADDITIONAL_PROPERTY_NOT_ALLOWED',
  ForbiddenProperty: 'FORBIDDEN_PROPERTY',
  ArrayMinItems: 'ARRAY_MIN_ITEMS',
  ArrayMaxItems: 'ARRAY_MAX_ITEMS',
  ArrayElementOutOfRange: 'ARRAY_ELEMENT_OUT_OF_RANGE',
  StringMinLength: 'STRING_MIN_LENGTH',
  StringMaxLength: 'STRING_MAX_LENGTH',
  EnumMismatch: 'ENUM_MISMATCH',
  ConstMismatch: 'CONST_MISMATCH',
  NumberMinimum: 'NUMBER_MINIMUM',
  NumberMaximum: 'NUMBER_MAXIMUM',
  NumberPrefixOutOfRange: 'NUMBER_PREFIX_OUT_OF_RANGE',
  UnionBranchesExhausted: 'UNION_BRANCHES_EXHAUSTED',
  OneOfMultipleBranches: 'ONE_OF_MULTIPLE_BRANCHES',
  InvalidCheckpoint: 'INVALID_CHECKPOINT',
} as const;

export type ViolationCodeName =
  (typeof ViolationCode)[keyof typeof ViolationCode];

export interface RejectedBranch {
  index: number;
  choices: UnionChoice[];
  code: string;
  message: string;
  offset: number;
}

export interface ConstraintViolation {
  code: string;
  message: string;
  /** Zero-based byte offset of the byte that immediately violated the rule. */
  offset: number;
  /** One-based byte position, equal to offset + 1 for an in-stream byte. */
  position: number;
  byte: number | null;
  byteHex: string | null;
  /** Readable path such as `user.name` or `items[0]`. */
  path: string;
  /** RFC 6901 JSON Pointer. */
  pointer: string;
  segments: (string | number)[];
  rule?: string;
  expected?: unknown;
  actual?: unknown;
  rejectedBranches?: RejectedBranch[];
  atEnd?: boolean;
}

export type DecisionStatus = 'accepted' | 'rejected';

export interface ByteDecision {
  offset: number;
  accepted: boolean;
  status: DecisionStatus;
  phase: string;
  path: string;
  pointer: string;
  violation: ConstraintViolation | null;
}

export interface PushOptions {
  stopOnError?: boolean;
  onDecision?: (decision: ByteDecision) => void;
}

export interface PushResult {
  accepted: boolean;
  processedBytes: number;
  totalOffset: number;
  complete: boolean;
  error: ConstraintViolation | null;
  decision: ByteDecision | null;
  decisions?: ByteDecision[];
}

export interface ValidationResult {
  valid: boolean;
  complete: boolean;
  byteLength: number;
  error: ConstraintViolation | null;
  decisions?: ByteDecision[];
}

export interface Checkpoint {
  id: number;
  offset: number;
  schemaRootId: number;
  state: unknown;
  stateBytes: number;
  createdAt: number;
}

export interface RestoreResult {
  restored: boolean;
  offset: number;
  checkpointId: number;
}

export interface MachineOptions {
  recordDecisions?: boolean;
  onDecision?: (decision: ByteDecision) => void;
  /** Compact state-pool accounting limit for the active machine state. */
  statePoolLimitBytes?: number;
}
