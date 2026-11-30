import type { RegexAst } from "./ast.ts";
import { backtrack } from "./backtracking.ts";
import {
  firstCodepoint,
  representatives,
} from "./charset.ts";
import { transitionCharsets, type Nfa } from "./nfa.ts";
import {
  shortestNfaWord,
  type IdaWitness,
  type ProductAnalysis,
} from "./product.ts";

export interface Attack {
  readonly prefix: string;
  readonly pump: string;
  readonly suffix: string;
  readonly superlinear: boolean;
  readonly exponent: number;
  readonly samples: readonly AttackSample[];
}

export interface AttackSample {
  readonly pumpRepeats: number;
  readonly inputLength: number;
  readonly steps: number;
  readonly aborted: boolean;
}

export interface AttackOptions {
  maxSteps?: number;
  maxCandidates?: number;
}

const DEFAULT_MAX_STEPS = 1_000_000;
const PUMP_REPEATS = [2, 4, 6, 8, 10, 12] as const;

export function synthesizeEdaAttack(
  ast: RegexAst,
  analysis: ProductAnalysis,
  options: AttackOptions = {},
): Attack | undefined {
  const maxSteps = options.maxSteps ?? DEFAULT_MAX_STEPS;
  const candidates = analysis.eda.slice(0, options.maxCandidates ?? 12);
  let best: Attack | undefined;
  for (const witness of candidates) {
    for (const pump of pumpVariants(witness.pump)) {
      const attack = synthesizeWithSuffix(ast, analysis.graph.nfa, witness.prefix, pump, maxSteps);
      if (attack && (!best || attackRank(attack) < attackRank(best))) {
        best = attack;
      }
    }
  }
  return best;
}

export function synthesizeIdaAttack(
  ast: RegexAst,
  nfa: Nfa,
  ida: readonly IdaWitness[],
  options: AttackOptions = {},
): Attack | undefined {
  const maxSteps = options.maxSteps ?? DEFAULT_MAX_STEPS;
  const alphabet = representatives(transitionCharsets(nfa));
  let best: Attack | undefined;
  for (const witness of ida.slice(0, options.maxCandidates ?? 12)) {
    const pump = firstCodepoint(witness.overlap);
    if (!pump) {
      continue;
    }
    const prefixes = new Set<string>([""]);
    for (const state of witness.first.states) {
      const word = shortestNfaWord(nfa, state, alphabet);
      if (word) {
        prefixes.add(word.join(""));
      }
    }
    for (const prefix of prefixes) {
      const attack = synthesizeWithSuffix(ast, nfa, prefix, pump, maxSteps);
      if (attack && (!best || attackRank(attack) < attackRank(best))) {
        best = attack;
      }
    }
  }
  return best;
}

function synthesizeWithSuffix(
  ast: RegexAst,
  nfa: Nfa,
  prefix: string,
  pump: string,
  maxSteps: number,
): Attack | undefined {
  for (const suffix of suffixCandidates(nfa)) {
    const trial = `${prefix}${pump.repeat(4)}${suffix}`;
    const result = backtrack(ast, trial, { maxSteps: Math.min(maxSteps, 200_000) });
    if (result.matched) {
      continue;
    }
    const attack = measureAttack(ast, prefix, pump, suffix, maxSteps);
    if (attack && attack.superlinear) {
      return attack;
    }
  }
  return undefined;
}

function pumpVariants(pump: string): string[] {
  const replacements = ["a", "0", "A", " ", "_"];
  const variants = new Set<string>();
  for (const replacement of replacements) {
    variants.add(
      Array.from(pump, (character) => {
        const codepoint = character.codePointAt(0)!;
        return codepoint < 0x20 || codepoint > 0x7e ? replacement : character;
      }).join(""),
    );
  }
  variants.add(pump);
  return [...variants];
}

export function measureAttack(
  ast: RegexAst,
  prefix: string,
  pump: string,
  suffix: string,
  maxSteps = DEFAULT_MAX_STEPS,
): Attack | undefined {
  if (pump.length === 0) {
    return undefined;
  }
  const samples: AttackSample[] = [];
  for (const repeats of PUMP_REPEATS) {
    const input = `${prefix}${pump.repeat(repeats)}${suffix}`;
    const result = backtrack(ast, input, { maxSteps });
    if (result.matched) {
      return undefined;
    }
    samples.push({
      pumpRepeats: repeats,
      inputLength: input.length,
      steps: result.steps,
      aborted: result.aborted,
    });
    if (result.aborted) {
      break;
    }
  }
  if (samples.length < 2) {
    return undefined;
  }
  const exponent = estimateExponent(samples);
  return {
    prefix,
    pump,
    suffix,
    superlinear: exponent > 1.2,
    exponent,
    samples,
  };
}

function estimateExponent(samples: readonly AttackSample[]): number {
  const usable = samples.filter((sample) => sample.steps > 0);
  if (usable.length < 2) {
    return 1;
  }
  const first = usable[Math.max(0, usable.length - 3)];
  const last = usable[usable.length - 1];
  if (first.inputLength <= 0 || last.inputLength <= first.inputLength) {
    return 1;
  }
  const lengthRatio = last.inputLength / first.inputLength;
  const stepRatio = last.steps / first.steps;
  if (lengthRatio <= 1 || stepRatio <= 1) {
    return 1;
  }
  return Math.log(stepRatio) / Math.log(lengthRatio);
}

function attackRank(attack: Attack): number {
  return (
    attack.prefix.length * 10_000 +
    attack.pump.length * 100 +
    attack.suffix.length * 10 +
    (attack.superlinear ? 0 : 1)
  );
}

function suffixCandidates(nfa: Nfa): string[] {
  const charsets = transitionCharsets(nfa);
  const alphabet = new Set<string>();
  const preferred = ["!", "#", "@", "_", "-", " ", "\n", "\r", "\u0000", "a", "0", "A", "Z", "z", "~"];
  for (const character of preferred) {
    alphabet.add(character);
  }
  for (const character of representatives(charsets)) {
    alphabet.add(character);
  }

  const result = [""];
  const singles = [...alphabet];
  result.push(...singles);
  const pairSource = singles.slice(0, 10);
  for (const first of pairSource) {
    for (const second of pairSource) {
      result.push(`${first}${second}`);
    }
  }
  return [...new Set(result)];
}
