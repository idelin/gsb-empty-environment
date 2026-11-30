import type { RegexAst } from "./ast.ts";
import { synthesizeEdaAttack, synthesizeIdaAttack, type Attack } from "./attack.ts";
import { compileAst, type Nfa } from "./nfa.ts";
import { parseRegex } from "./parser.ts";
import {
  analyzeProduct,
  type EdaWitness,
  type IdaWitness,
  type ProductAnalysis,
  type ProductGraph,
} from "./product.ts";

export type ReDoSComplexity = "SAFE" | "POLYNOMIAL" | "EXPONENTIAL";

export interface AnalyzeOptions {
  maxStates?: number;
  maxProductNodes?: number;
  maxPumpConfigurations?: number;
  maxSteps?: number;
  maxAttackCandidates?: number;
  checkEmpirically?: boolean;
}

export interface ReDoSAnalysis {
  readonly pattern: string;
  readonly complexity: ReDoSComplexity;
  readonly safe: boolean;
  readonly eda: boolean;
  readonly ida: boolean;
  readonly attack?: Attack;
  readonly edaWitnesses: readonly EdaWitness[];
  readonly idaWitnesses: readonly IdaWitness[];
  readonly nfa: Nfa;
  readonly ast: RegexAst;
  readonly product: ProductGraph;
  readonly nfaStates: number;
  readonly productStates: number;
}

export function analyzeReDoS(
  pattern: string | RegExp,
  options: AnalyzeOptions = {},
): ReDoSAnalysis {
  if (typeof pattern !== "string" && pattern.flags.length > 0) {
    throw new TypeError(`Regular expression flags are not supported: ${pattern.flags}`);
  }
  const source = typeof pattern === "string" ? pattern : pattern.source;
  const ast = parseRegex(source);
  const nfa = compileAst(ast, { maxStates: options.maxStates });
  const productAnalysis: ProductAnalysis = analyzeProduct(nfa, {
    maxNodes: options.maxProductNodes,
    maxPumpConfigurations: options.maxPumpConfigurations,
  });

  const checkEmpirically = options.checkEmpirically ?? true;
  const edaAttack = productAnalysis.eda.length > 0
    ? synthesizeEdaAttack(ast, productAnalysis, {
        maxSteps: options.maxSteps,
        maxCandidates: options.maxAttackCandidates,
      })
    : undefined;
  const idaAttack = productAnalysis.ida.length > 0 && edaAttack === undefined
    ? synthesizeIdaAttack(ast, nfa, productAnalysis.ida, {
        maxSteps: options.maxSteps,
        maxCandidates: options.maxAttackCandidates,
      })
    : undefined;

  const eda = productAnalysis.eda.length > 0 && (!checkEmpirically || edaAttack !== undefined);
  const ida = productAnalysis.ida.length > 0 && (!checkEmpirically || idaAttack !== undefined);
  const complexity: ReDoSComplexity = eda
    ? "EXPONENTIAL"
    : ida
      ? "POLYNOMIAL"
      : "SAFE";

  return {
    pattern: source,
    complexity,
    safe: complexity === "SAFE",
    eda,
    ida,
    ...((edaAttack ?? idaAttack) ? { attack: edaAttack ?? idaAttack } : {}),
    edaWitnesses: productAnalysis.eda,
    idaWitnesses: productAnalysis.ida,
    nfa,
    ast,
    product: productAnalysis.graph,
    nfaStates: nfa.states.length,
    productStates: productAnalysis.graph.nodes.length,
  };
}

export function classifyRegex(pattern: string | RegExp, options?: AnalyzeOptions): ReDoSComplexity {
  return analyzeReDoS(pattern, options).complexity;
}

export function isSafeRegex(pattern: string | RegExp, options?: AnalyzeOptions): boolean {
  return analyzeReDoS(pattern, options).safe;
}

export function synthesizeAttack(
  pattern: string | RegExp,
  options?: AnalyzeOptions,
): Attack | undefined {
  return analyzeReDoS(pattern, options).attack;
}

export const analyzeRegex = analyzeReDoS;
export const detectReDoS = analyzeReDoS;
export const generateAttack = synthesizeAttack;
