import type { CharSet } from "./charset.ts";

export type AnchorKind = "start" | "end";

export interface EmptyNode {
  type: "empty";
}

export interface LiteralNode {
  type: "literal";
  value: string;
  charset: CharSet;
}

export interface ClassNode {
  type: "class";
  raw: string;
  charset: CharSet;
}

export interface DotNode {
  type: "dot";
  charset: CharSet;
}

export interface AnchorNode {
  type: "anchor";
  kind: AnchorKind;
}

export interface GroupNode {
  type: "group";
  capturing: boolean;
  body: RegexNode;
}

export interface ConcatNode {
  type: "concat";
  items: RegexNode[];
}

export interface AlternationNode {
  type: "alternation";
  alternatives: RegexNode[];
}

export interface RepeatNode {
  type: "repeat";
  body: RegexNode;
  min: number;
  max: number | null;
  greedy: boolean;
}

export type RegexNode =
  | EmptyNode
  | LiteralNode
  | ClassNode
  | DotNode
  | AnchorNode
  | GroupNode
  | ConcatNode
  | AlternationNode
  | RepeatNode;

export interface RegexAst {
  type: "regex";
  source: string;
  body: RegexNode;
}

export function walkRegex(node: RegexNode, visit: (node: RegexNode) => void): void {
  visit(node);
  switch (node.type) {
    case "group":
      walkRegex(node.body, visit);
      break;
    case "concat":
      for (const item of node.items) {
        walkRegex(item, visit);
      }
      break;
    case "alternation":
      for (const alternative of node.alternatives) {
        walkRegex(alternative, visit);
      }
      break;
    case "repeat":
      walkRegex(node.body, visit);
      break;
    default:
      break;
  }
}

export function isAlwaysEmpty(node: RegexNode): boolean {
  switch (node.type) {
    case "empty":
      return true;
    case "anchor":
      return true;
    case "group":
      return isAlwaysEmpty(node.body);
    case "concat":
      return node.items.every(isAlwaysEmpty);
    case "alternation":
      return node.alternatives.every(isAlwaysEmpty);
    case "repeat":
      return node.max === 0 || isAlwaysEmpty(node.body);
    default:
      return false;
  }
}
