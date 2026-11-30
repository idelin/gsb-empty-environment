import type { RegexAst, RegexNode } from "./ast.ts";
import { parseRegex, type ParseOptions } from "./parser.ts";
import type { CharSet } from "./charset.ts";

export interface NfaTransition {
  readonly to: number;
  readonly charset: CharSet;
}

export interface NfaState {
  readonly id: number;
  readonly epsilon: number[];
  readonly transitions: NfaTransition[];
  readonly anchor: "start" | "end" | null;
}

export interface Nfa {
  readonly ast: RegexAst;
  readonly states: readonly NfaState[];
  readonly start: number;
  readonly accept: number;
}

export interface CompileOptions extends ParseOptions {
  maxStates?: number;
}

const DEFAULT_MAX_STATES = 100_000;

interface Fragment {
  start: number;
  end: number;
}

export class NfaCompileError extends Error {
  constructor(message: string) {
    super(message);
    this.name = "NfaCompileError";
  }
}

class ThompsonCompiler {
  private readonly states: NfaState[] = [];
  private readonly maxStates: number;

  constructor(maxStates: number) {
    this.maxStates = maxStates;
  }

  compile(ast: RegexAst): Nfa {
    const fragment = this.compileNode(ast.body);
    if (this.states.length === 0) {
      throw new NfaCompileError("NFA compiler produced no states");
    }
    return {
      ast,
      states: this.states,
      start: fragment.start,
      accept: fragment.end,
    };
  }

  private state(anchor: "start" | "end" | null = null): number {
    if (this.states.length >= this.maxStates) {
      throw new NfaCompileError(`NFA exceeds the ${this.maxStates}-state limit`);
    }
    const state: NfaState = {
      id: this.states.length,
      epsilon: [],
      transitions: [],
      anchor,
    };
    this.states.push(state);
    return state.id;
  }

  private epsilon(from: number, to: number): void {
    this.states[from].epsilon.push(to);
  }

  private transition(from: number, to: number, charset: CharSet): void {
    this.states[from].transitions.push({ to, charset });
  }

  private compileNode(node: RegexNode): Fragment {
    switch (node.type) {
      case "empty": {
        const start = this.state();
        const end = this.state();
        this.epsilon(start, end);
        return { start, end };
      }
      case "literal":
      case "class":
      case "dot": {
        const start = this.state();
        const end = this.state();
        this.transition(start, end, node.charset);
        return { start, end };
      }
      case "anchor": {
        const start = this.state(node.kind);
        const end = this.state();
        this.epsilon(start, end);
        return { start, end };
      }
      case "group":
        return this.compileNode(node.body);
      case "concat":
        return this.compileConcat(node.items);
      case "alternation":
        return this.compileAlternation(node.alternatives);
      case "repeat":
        return this.compileRepeat(node);
    }
  }

  private compileConcat(items: readonly RegexNode[]): Fragment {
    if (items.length === 0) {
      return this.compileNode({ type: "empty" });
    }
    let result = this.compileNode(items[0]);
    for (let index = 1; index < items.length; index += 1) {
      const next = this.compileNode(items[index]);
      this.epsilon(result.end, next.start);
      result = { start: result.start, end: next.end };
    }
    return result;
  }

  private compileAlternation(alternatives: readonly RegexNode[]): Fragment {
    if (alternatives.length === 0) {
      return this.compileNode({ type: "empty" });
    }
    const start = this.state();
    const end = this.state();
    for (const alternative of alternatives) {
      const fragment = this.compileNode(alternative);
      this.epsilon(start, fragment.start);
      this.epsilon(fragment.end, end);
    }
    return { start, end };
  }

  private compileRepeat(node: Extract<RegexNode, { type: "repeat" }>): Fragment {
    if (node.max === 0) {
      return this.compileNode({ type: "empty" });
    }
    if (node.max === null) {
      return this.compileUnboundedRepeat(node);
    }
    return this.compileBoundedRepeat(node.body, node.min, node.max);
  }

  private compileUnboundedRepeat(node: Extract<RegexNode, { type: "repeat" }>): Fragment {
    if (node.min === 0) {
      const start = this.state();
      const end = this.state();
      const body = this.compileNode(node.body);
      this.epsilon(start, end);
      this.epsilon(start, body.start);
      this.epsilon(body.end, end);
      this.epsilon(body.end, body.start);
      return { start, end };
    }
    if (node.min === 1) {
      const start = this.state();
      const end = this.state();
      const body = this.compileNode(node.body);
      this.epsilon(start, body.start);
      this.epsilon(body.end, end);
      this.epsilon(body.end, body.start);
      return { start, end };
    }
    return this.compileBoundedRepeat(node.body, node.min, null);
  }

  private compileBoundedRepeat(
    bodyNode: RegexNode,
    min: number,
    max: number | null,
  ): Fragment {
    const mandatory: Fragment[] = [];
    for (let index = 0; index < min; index += 1) {
      mandatory.push(this.compileNode(bodyNode));
    }
    if (max === null) {
      mandatory.push(this.compileUnboundedRepeat({ type: "repeat", body: bodyNode, min: 1, max: null, greedy: true }));
      return this.chain(mandatory);
    }
    const optionalCount = max - min;
    const start = this.state();
    let cursor = start;
    for (let index = 0; index < optionalCount; index += 1) {
      const body = this.compileNode(bodyNode);
      const next = this.state();
      this.epsilon(cursor, next);
      this.epsilon(cursor, body.start);
      this.epsilon(body.end, next);
      cursor = next;
    }
    const end = cursor;
    if (mandatory.length === 0) {
      return { start, end };
    }
    const mandatoryFragment = this.chain(mandatory);
    this.epsilon(mandatoryFragment.end, start);
    return { start: mandatoryFragment.start, end };
  }

  private chain(fragments: readonly Fragment[]): Fragment {
    if (fragments.length === 0) {
      return this.compileNode({ type: "empty" });
    }
    let result = fragments[0];
    for (let index = 1; index < fragments.length; index += 1) {
      const next = fragments[index];
      this.epsilon(result.end, next.start);
      result = { start: result.start, end: next.end };
    }
    return result;
  }
}

export function compileAst(ast: RegexAst, options: CompileOptions = {}): Nfa {
  return new ThompsonCompiler(options.maxStates ?? DEFAULT_MAX_STATES).compile(ast);
}

export function compileRegex(source: string, options: CompileOptions = {}): Nfa {
  return compileAst(parseRegex(source, options), options);
}

export function epsilonClosure(nfa: Nfa, seeds: Iterable<number>): Set<number> {
  const result = new Set<number>();
  const stack = [...seeds];
  while (stack.length > 0) {
    const state = stack.pop()!;
    if (result.has(state)) {
      continue;
    }
    result.add(state);
    for (const target of nfa.states[state].epsilon) {
      if (!result.has(target)) {
        stack.push(target);
      }
    }
  }
  return result;
}

export function stepStates(
  nfa: Nfa,
  states: Iterable<number>,
  codepoint: number,
  close = true,
): Set<number> {
  const targets = new Set<number>();
  const source = close ? epsilonClosure(nfa, states) : new Set(states);
  for (const state of source) {
    for (const transition of nfa.states[state].transitions) {
      if (charsetContains(transition.charset, codepoint)) {
        targets.add(transition.to);
      }
    }
  }
  return close ? epsilonClosure(nfa, targets) : targets;
}

function charsetContains(set: CharSet, codepoint: number): boolean {
  for (const range of set.ranges) {
    if (codepoint < range.lo) {
      return false;
    }
    if (codepoint <= range.hi) {
      return true;
    }
  }
  return false;
}

export function transitionCharsets(nfa: Nfa): CharSet[] {
  return nfa.states.flatMap((state) => state.transitions.map((transition) => transition.charset));
}

export function nfaCanReach(nfa: Nfa, from: number, to: number): boolean {
  const seen = new Set<number>();
  const stack = [from];
  while (stack.length > 0) {
    const state = stack.pop()!;
    if (state === to) {
      return true;
    }
    if (seen.has(state)) {
      continue;
    }
    seen.add(state);
    stack.push(...nfa.states[state].epsilon);
    for (const transition of nfa.states[state].transitions) {
      stack.push(transition.to);
    }
  }
  return false;
}

export function nfaCanReachAccept(nfa: Nfa, from: number): boolean {
  return nfaCanReach(nfa, from, nfa.accept);
}
