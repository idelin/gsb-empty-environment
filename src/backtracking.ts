import type { RegexAst, RegexNode } from "./ast.ts";
import { contains } from "./charset.ts";
import { parseRegex } from "./parser.ts";

export interface BacktrackingOptions {
  maxSteps?: number;
  anchored?: boolean;
}

export interface BacktrackingResult {
  readonly matched: boolean;
  readonly steps: number;
  readonly aborted: boolean;
  readonly matchStart?: number;
  readonly matchEnd?: number;
}

export class BacktrackingStepLimitError extends Error {
  constructor(limit: number) {
    super(`Backtracking step limit of ${limit} exceeded`);
    this.name = "BacktrackingStepLimitError";
  }
}

type Continuation = (position: number) => boolean;

class BacktrackingMatcher {
  private readonly ast: RegexAst;
  private readonly input: string;
  private readonly maxSteps: number;
  private steps = 0;
  private matchStart: number | undefined;
  private matchEnd: number | undefined;
  private aborted = false;

  constructor(ast: RegexAst, input: string, maxSteps: number) {
    this.ast = ast;
    this.input = input;
    this.maxSteps = maxSteps;
  }

  run(anchored: boolean): BacktrackingResult {
    try {
      const starts = anchored ? [0] : Array.from({ length: this.input.length + 1 }, (_, index) => index);
      for (const start of starts) {
        const matched = this.matchNode(this.ast.body, start, (end) => {
          this.matchStart = start;
          this.matchEnd = end;
          return true;
        });
        if (matched) {
          break;
        }
      }
    } catch (error) {
      if (error instanceof BacktrackingStepLimitError) {
        this.aborted = true;
      } else {
        throw error;
      }
    }
    return {
      matched: this.matchStart !== undefined,
      steps: this.steps,
      aborted: this.aborted,
      ...(this.matchStart !== undefined ? { matchStart: this.matchStart } : {}),
      ...(this.matchEnd !== undefined ? { matchEnd: this.matchEnd } : {}),
    };
  }

  private step(): void {
    this.steps += 1;
    if (this.steps > this.maxSteps) {
      throw new BacktrackingStepLimitError(this.maxSteps);
    }
  }

  private matchNode(node: RegexNode, position: number, continuation: Continuation): boolean {
    this.step();
    switch (node.type) {
      case "empty":
        return continuation(position);
      case "literal":
        return this.input.startsWith(node.value, position)
          ? continuation(position + node.value.length)
          : false;
      case "class":
      case "dot": {
        if (position >= this.input.length) {
          return false;
        }
        const codepoint = this.input.codePointAt(position)!;
        const value = String.fromCodePoint(codepoint);
        return contains(node.charset, codepoint)
          ? continuation(position + value.length)
          : false;
      }
      case "anchor":
        return (node.kind === "start" ? position === 0 : position === this.input.length)
          ? continuation(position)
          : false;
      case "group":
        return this.matchNode(node.body, position, continuation);
      case "concat":
        return this.matchConcat(node.items, 0, position, continuation);
      case "alternation":
        for (const alternative of node.alternatives) {
          if (this.matchNode(alternative, position, continuation)) {
            return true;
          }
        }
        return false;
      case "repeat":
        return this.matchRepeat(node, position, continuation);
    }
  }

  private matchConcat(
    items: readonly RegexNode[],
    index: number,
    position: number,
    continuation: Continuation,
  ): boolean {
    this.step();
    if (index === items.length) {
      return continuation(position);
    }
    return this.matchNode(items[index], position, (next) =>
      this.matchConcat(items, index + 1, next, continuation),
    );
  }

  private matchRepeat(
    node: Extract<RegexNode, { type: "repeat" }>,
    position: number,
    continuation: Continuation,
  ): boolean {
    const loop = (current: number, count: number): boolean => {
      this.step();
      const canStop = count >= node.min;
      const canContinue = node.max === null || count < node.max;

      if (node.greedy) {
        if (canContinue) {
          const matchedMore = this.matchNode(node.body, current, (next) => {
            if (next === current) {
              return count + 1 >= node.min ? continuation(next) : loop(next, count + 1);
            }
            return loop(next, count + 1);
          });
          if (matchedMore) {
            return true;
          }
        }
        return canStop ? continuation(current) : false;
      }

      if (canStop && continuation(current)) {
        return true;
      }
      if (!canContinue) {
        return false;
      }
      return this.matchNode(node.body, current, (next) => {
        if (next === current) {
          return count + 1 >= node.min ? continuation(next) : loop(next, count + 1);
        }
        return loop(next, count + 1);
      });
    };

    return loop(position, 0);
  }
}

export function backtrack(
  pattern: string | RegexAst,
  input: string,
  options: BacktrackingOptions = {},
): BacktrackingResult {
  const ast = typeof pattern === "string" ? parseRegex(pattern) : pattern;
  return new BacktrackingMatcher(ast, input, options.maxSteps ?? 1_000_000).run(
    options.anchored ?? false,
  );
}

export function isMatch(pattern: string | RegexAst, input: string): boolean {
  return backtrack(pattern, input).matched;
}

export const simulateBacktracking = backtrack;
