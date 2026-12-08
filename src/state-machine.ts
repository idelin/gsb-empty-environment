export {
  IncrementalConstraintStateMachine,
  createIncrementalValidator,
  validateBytes,
} from './machine.ts';

import { IncrementalConstraintStateMachine } from './machine.ts';

export const IncrementalStateMachine = IncrementalConstraintStateMachine;
export const ConstraintStateMachine = IncrementalConstraintStateMachine;
export const StateMachine = IncrementalConstraintStateMachine;

export default IncrementalConstraintStateMachine;
