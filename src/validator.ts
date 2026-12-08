export * from './machine.ts';
export * from './types.ts';

import { IncrementalConstraintStateMachine } from './machine.ts';

export const IncrementalValidator = IncrementalConstraintStateMachine;
export const IncrementalSchemaValidator = IncrementalConstraintStateMachine;
export const ConstraintValidator = IncrementalConstraintStateMachine;

export default IncrementalConstraintStateMachine;
