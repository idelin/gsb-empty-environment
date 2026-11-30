import type { ReDoSComplexity } from "./analyzer.ts";

export interface ReDoSCorpusEntry {
  readonly name: string;
  readonly pattern: string;
  readonly expected: ReDoSComplexity;
  readonly description: string;
}

export const CLASSIC_REDOS_CORPUS: readonly ReDoSCorpusEntry[] = [
  {
    name: "nested-quantifier",
    pattern: "^(a+)+$",
    expected: "EXPONENTIAL",
    description: "The canonical nested-plus ReDoS pattern.",
  },
  {
    name: "overlapping-alternation",
    pattern: "^(a|aa)+$",
    expected: "EXPONENTIAL",
    description: "Overlapping alternatives create exponentially many partitions.",
  },
  {
    name: "duplicate-alternation",
    pattern: "^(a|a)+$",
    expected: "EXPONENTIAL",
    description: "Identical alternatives double the number of NFA paths.",
  },
  {
    name: "star-of-star",
    pattern: "^(a*)*$",
    expected: "EXPONENTIAL",
    description: "A starred expression containing another star.",
  },
  {
    name: "word-space-loop",
    pattern: "^(\\w+\\s?)*$",
    expected: "EXPONENTIAL",
    description: "Optional whitespace inside a repeated group is ambiguous.",
  },
  {
    name: "bounded-alternation-loop",
    pattern: "^([a-z]{2,4})+$",
    expected: "EXPONENTIAL",
    description: "Variable bounded chunks compose exponentially many ways.",
  },
  {
    name: "adjacent-plus",
    pattern: "^a+a+$",
    expected: "POLYNOMIAL",
    description: "Two adjacent loops accept overlapping character runs.",
  },
  {
    name: "adjacent-digits",
    pattern: "^\\d+\\d+$",
    expected: "POLYNOMIAL",
    description: "Two overlapping digit loops cause quadratic backtracking.",
  },
  {
    name: "adjacent-stars",
    pattern: "^[a-z]*[a-z]*$",
    expected: "POLYNOMIAL",
    description: "Adjacent stars over the same character class.",
  },
];

export const SAFE_LINEAR_CORPUS: readonly ReDoSCorpusEntry[] = [
  {
    name: "simple-email",
    pattern: "^[a-z]+@[a-z]+\\.[a-z]+$",
    expected: "SAFE",
    description: "The @ and dot separators prevent run splitting.",
  },
  {
    name: "iso-date",
    pattern: "^\\d{4}-\\d{2}-\\d{2}$",
    expected: "SAFE",
    description: "Only bounded repetitions are present.",
  },
  {
    name: "disjoint-runs",
    pattern: "^a+b+$",
    expected: "SAFE",
    description: "Disjoint character sets cannot overlap.",
  },
  {
    name: "disjoint-alternation",
    pattern: "^(a|b)+$",
    expected: "SAFE",
    description: "Alternatives consume different first characters.",
  },
  {
    name: "fixed-two-char-group",
    pattern: "^(?:ab)+$",
    expected: "SAFE",
    description: "Every loop iteration consumes a deterministic two-byte word.",
  },
  {
    name: "bounded-repeat",
    pattern: "^a{1,5}$",
    expected: "SAFE",
    description: "A bounded quantifier has no pumpable loop.",
  },
  {
    name: "separated-loops",
    pattern: "^(?:[^@]+@)+[^@]+$",
    expected: "SAFE",
    description: "A mandatory @ separates the two loop sets.",
  },
  {
    name: "uuid",
    pattern: "^[0-9a-f]{8}-[0-9a-f]{4}-[1-5][0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$",
    expected: "SAFE",
    description: "A heavily hyphenated UUID format with finite lengths.",
  },
];

export const REDOS_CORPUS: readonly ReDoSCorpusEntry[] = [
  ...CLASSIC_REDOS_CORPUS,
  ...SAFE_LINEAR_CORPUS,
];
