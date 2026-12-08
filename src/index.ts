export {
  IncrementalConstraintStateMachine,
  createIncrementalValidator,
  validateBytes,
  STATE_POOL_LIMIT_BYTES,
} from './machine.ts';
export { SchemaCompiler } from './schema-compiler.ts';
export type {
  CompiledSchema,
  CompiledArrayConstraint,
  CompiledNumberConstraint,
  CompiledObjectConstraint,
  CompiledStringConstraint,
  CompiledUnionConstraint,
} from './schema-compiler.ts';
export {
  ViolationCode,
} from './types.ts';
export type {
  ByteDecision,
  ByteInput,
  Checkpoint,
  ConstraintViolation,
  JsonScalar,
  MachineOptions,
  PushOptions,
  PushResult,
  RestoreResult,
  SchemaDefinition,
  SchemaTypeName,
  UnionChoice,
  ValidationResult,
  ViolationCodeName,
} from './types.ts';
export type {
  CandidateRuntime,
  ContainerFrame,
  MachineState,
  ValueRuntime,
} from './runtime.ts';

import { IncrementalConstraintStateMachine } from './machine.ts';

/**
 * Convenience alias for callers that prefer a validator-style name.
 */
export const IncrementalValidator = IncrementalConstraintStateMachine;
export const ConstraintStateMachine = IncrementalConstraintStateMachine;
export const IncrementalStateMachine = IncrementalConstraintStateMachine;
export const IncrementalSchemaValidator = IncrementalConstraintStateMachine;

export default IncrementalConstraintStateMachine;
