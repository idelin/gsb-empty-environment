import {
  contains,
  firstCodepoint,
  intersect,
  intersects,
  representatives,
  union,
  type CharSet,
} from "./charset.ts";
import {
  epsilonClosure,
  nfaCanReachAccept,
  transitionCharsets,
  type Nfa,
} from "./nfa.ts";

export interface ProductEdge {
  readonly to: number;
  readonly symbol: string | null;
  readonly codepoint: number | null;
  readonly leftEdge: number | null;
  readonly rightEdge: number | null;
}

export interface ProductNode {
  readonly index: number;
  readonly q1: number;
  readonly q2: number;
  readonly edges: ProductEdge[];
}

export interface ProductGraph {
  readonly nfa: Nfa;
  readonly nodes: readonly ProductNode[];
  readonly initial: number;
  readonly alphabet: readonly string[];
  readonly nodeIndex: ReadonlyMap<string, number>;
}

export interface EdaWitness {
  readonly state: number;
  readonly prefix: string;
  readonly pump: string;
  readonly productPrefix: readonly number[];
  readonly productPump: readonly number[];
}

export interface NfaLoop {
  readonly id: number;
  readonly states: readonly number[];
  readonly charset: CharSet;
}

export interface IdaWitness {
  readonly first: NfaLoop;
  readonly second: NfaLoop;
  readonly overlap: CharSet;
}

export interface ProductAnalysis {
  readonly graph: ProductGraph;
  readonly eda: readonly EdaWitness[];
  readonly ida: readonly IdaWitness[];
}

export interface ProductOptions {
  maxNodes?: number;
  maxPumpConfigurations?: number;
}

export class ProductLimitError extends Error {
  constructor(limit: number) {
    super(`Product automaton exceeds the ${limit}-node limit`);
    this.name = "ProductLimitError";
  }
}

const DEFAULT_MAX_NODES = 250_000;
const DEFAULT_MAX_PUMP_CONFIGURATIONS = 100_000;

interface Parent {
  previous: number;
  symbol: string | null;
}

function pairKey(q1: number, q2: number): string {
  return `${q1},${q2}`;
}

export function buildProductGraph(nfa: Nfa, options: ProductOptions = {}): ProductGraph {
  const maxNodes = options.maxNodes ?? DEFAULT_MAX_NODES;
  const alphabet = representatives(transitionCharsets(nfa));
  const alphabetEntries = alphabet.map((symbol) => ({
    symbol,
    codepoint: symbol.codePointAt(0)!,
  }));
  const nodes: ProductNode[] = [];
  const nodeIndex = new Map<string, number>();
  const queue: number[] = [];

  const getNode = (q1: number, q2: number): number => {
    const key = pairKey(q1, q2);
    const existing = nodeIndex.get(key);
    if (existing !== undefined) {
      return existing;
    }
    if (nodes.length >= maxNodes) {
      throw new ProductLimitError(maxNodes);
    }
    const node: ProductNode = {
      index: nodes.length,
      q1,
      q2,
      edges: [],
    };
    nodes.push(node);
    nodeIndex.set(key, node.index);
    queue.push(node.index);
    return node.index;
  };

  const initial = getNode(nfa.start, nfa.start);

  for (let cursor = 0; cursor < queue.length; cursor += 1) {
    const node = nodes[queue[cursor]];
    const left = nfa.states[node.q1];
    const right = nfa.states[node.q2];

    for (let index = 0; index < left.epsilon.length; index += 1) {
      const target = getNode(left.epsilon[index], node.q2);
      addEdge(node, {
        to: target,
        symbol: null,
        codepoint: null,
        leftEdge: node.q1 * 1_000_000 + index,
        rightEdge: null,
      });
    }
    for (let index = 0; index < right.epsilon.length; index += 1) {
      const target = getNode(node.q1, right.epsilon[index]);
      addEdge(node, {
        to: target,
        symbol: null,
        codepoint: null,
        leftEdge: null,
        rightEdge: node.q2 * 1_000_000 + index,
      });
    }

    for (const { symbol, codepoint } of alphabetEntries) {
      const leftTransitions: { index: number; to: number }[] = [];
      const rightTransitions: { index: number; to: number }[] = [];
      for (let index = 0; index < left.transitions.length; index += 1) {
        if (contains(left.transitions[index].charset, codepoint)) {
          leftTransitions.push({ index, to: left.transitions[index].to });
        }
      }
      for (let index = 0; index < right.transitions.length; index += 1) {
        if (contains(right.transitions[index].charset, codepoint)) {
          rightTransitions.push({ index, to: right.transitions[index].to });
        }
      }
      for (const leftTransition of leftTransitions) {
        for (const rightTransition of rightTransitions) {
          const target = getNode(leftTransition.to, rightTransition.to);
          addEdge(node, {
            to: target,
            symbol,
            codepoint,
            leftEdge: node.q1 * 1_000_000 + leftTransition.index,
            rightEdge: node.q2 * 1_000_000 + rightTransition.index,
          });
        }
      }
    }
  }

  return { nfa, nodes, initial, alphabet, nodeIndex };
}

function addEdge(node: ProductNode, edge: ProductEdge): void {
  if (
    node.edges.some(
      (existing) =>
        existing.to === edge.to &&
        existing.symbol === edge.symbol &&
        existing.leftEdge === edge.leftEdge &&
        existing.rightEdge === edge.rightEdge,
    )
  ) {
    return;
  }
  node.edges.push(edge);
}

export function findDiagonalProductNode(
  graph: ProductGraph,
  state: number,
): number | undefined {
  return graph.nodeIndex.get(pairKey(state, state));
}

export function shortestProductPath(
  graph: ProductGraph,
  from: number,
  to: number,
): { nodes: number[]; symbols: string[] } | undefined {
  if (from === to) {
    return { nodes: [from], symbols: [] };
  }
  const parents = new Map<number, Parent>();
  const queue = [from];
  const seen = new Set<number>([from]);
  for (let cursor = 0; cursor < queue.length; cursor += 1) {
    const current = queue[cursor];
    for (const edge of graph.nodes[current].edges) {
      if (seen.has(edge.to)) {
        continue;
      }
      seen.add(edge.to);
      parents.set(edge.to, {
        previous: current,
        symbol: edge.symbol,
      });
      queue.push(edge.to);
      if (edge.to === to) {
        const reversedIndices = [to];
        const reversedSymbols: string[] = [];
        let node = to;
        while (node !== from) {
          const parent = parents.get(node)!;
          if (parent.symbol !== null) {
            reversedSymbols.push(parent.symbol);
          }
          node = parent.previous;
          reversedIndices.push(node);
        }
        return {
          nodes: reversedIndices.reverse(),
          symbols: reversedSymbols.reverse(),
        };
      }
    }
  }
  return undefined;
}

export function findEdaWitnesses(
  graph: ProductGraph,
  options: { requireAcceptReachable?: boolean; maxConfigurations?: number } = {},
): EdaWitness[] {
  const witnesses: EdaWitness[] = [];
  const alphabet = graph.alphabet;
  const closureNumbers = new Map<number, Map<number, 1 | 2>>();
  for (const diagonal of graph.nodes) {
    if (diagonal.q1 !== diagonal.q2) {
      continue;
    }
    const state = diagonal.q1;
    if (options.requireAcceptReachable !== false && !nfaCanReachAccept(graph.nfa, state)) {
      continue;
    }
    const pump = findAmbiguousPumpByPathCount(
      graph.nfa,
      state,
      alphabet,
      closureNumbers,
      options.maxConfigurations ?? DEFAULT_MAX_PUMP_CONFIGURATIONS,
    );
    if (!pump) {
      continue;
    }
    const prefix = shortestNfaWord(graph.nfa, state, alphabet);
    if (prefix === undefined) {
      continue;
    }
    witnesses.push({
      state,
      prefix: prefix.join(""),
      pump: pump.join(""),
      productPrefix: [],
      productPump: [],
    });
  }
  witnesses.sort(
    (left, right) =>
      left.pump.length - right.pump.length ||
      left.prefix.length - right.prefix.length ||
      left.state - right.state,
  );
  return witnesses;
}

export function findAmbiguousPumpByPathCount(
  nfa: Nfa,
  state: number,
  alphabet: readonly string[],
  closureCache: Map<number, Map<number, 1 | 2>>,
  maxConfigurations = DEFAULT_MAX_PUMP_CONFIGURATIONS,
): string[] | undefined {
  const start = closureOfCounts(
    nfa,
    new Map<number, 1 | 2>([[state, 1]]),
    closureCache,
  );
  const startKey = countConfigKey(start);
  const queue = [start];
  const parents = new Map<string, { previous: string; symbol: string }>();
  const seen = new Set<string>([startKey]);

  for (let cursor = 0; cursor < queue.length; cursor += 1) {
    if (queue.length > maxConfigurations) {
      return undefined;
    }
    const current = queue[cursor];
    const currentKey = countConfigKey(current);
    for (const symbol of alphabet) {
      const codepoint = symbol.codePointAt(0)!;
      const advanced = advanceCountConfig(nfa, current, codepoint, closureCache);
      if (advanced.size === 0) {
        continue;
      }
      const key = countConfigKey(advanced);
      if (seen.has(key)) {
        continue;
      }
      seen.add(key);
      parents.set(key, { previous: currentKey, symbol });
      queue.push(advanced);
      if ((advanced.get(state) ?? 0) >= 2) {
        const symbols: string[] = [];
        let configKey = key;
        while (configKey !== startKey) {
          const parent = parents.get(configKey)!;
          symbols.push(parent.symbol);
          configKey = parent.previous;
        }
        return symbols.reverse();
      }
    }
  }
  return undefined;
}

type PathCount = 1 | 2;
type CountConfig = Map<number, PathCount>;

function addCount(map: CountConfig, state: number, count: PathCount): void {
  const next = Math.min(2, (map.get(state) ?? 0) + count) as PathCount;
  map.set(state, next);
}

function closureOfCounts(
  nfa: Nfa,
  seeds: CountConfig,
  cache: Map<number, Map<number, 1 | 2>>,
): CountConfig {
  const result: CountConfig = new Map();
  for (const [seed, seedCount] of seeds) {
    let paths = cache.get(seed);
    if (!paths) {
      paths = epsilonPathCounts(nfa, seed);
      cache.set(seed, paths);
    }
    for (const [state, count] of paths) {
      addCount(result, state, Math.min(2, seedCount * count) as PathCount);
    }
  }
  return result;
}

function epsilonPathCounts(nfa: Nfa, start: number): Map<number, PathCount> {
  const counts: CountConfig = new Map([[start, 1]]);
  const stack: { state: number; visited: ReadonlySet<number> }[] = [
    { state: start, visited: new Set([start]) },
  ];
  let exploredPaths = 0;
  while (stack.length > 0 && exploredPaths < 20_000) {
    const current = stack.pop()!;
    exploredPaths += 1;
    for (const target of nfa.states[current.state].epsilon) {
      addCount(counts, target, 1);
      if (!current.visited.has(target)) {
        const visited = new Set(current.visited);
        visited.add(target);
        stack.push({ state: target, visited });
      }
    }
  }
  if (stack.length > 0) {
    const reachable = epsilonClosure(nfa, [start]);
    for (const state of reachable) {
      counts.set(state, 2);
    }
  }
  return counts;
}

function advanceCountConfig(
  nfa: Nfa,
  config: CountConfig,
  codepoint: number,
  cache: Map<number, Map<number, 1 | 2>>,
): CountConfig {
  const advanced: CountConfig = new Map();
  for (const [state, count] of config) {
    for (const transition of nfa.states[state].transitions) {
      if (contains(transition.charset, codepoint)) {
        addCount(advanced, transition.to, count);
      }
    }
  }
  return advanced.size === 0 ? advanced : closureOfCounts(nfa, advanced, cache);
}

function countConfigKey(config: CountConfig): string {
  return [...config.entries()]
    .sort((left, right) => left[0] - right[0])
    .map(([state, count]) => `${state}:${count}`)
    .join(",");
}

export function shortestNfaWord(
  nfa: Nfa,
  target: number,
  alphabet: readonly string[],
): string[] | undefined {
  if (nfa.start === target) {
    return [];
  }
  const queue = [nfa.start];
  const parents = new Map<number, { previous: number; symbol: string | null }>();
  const seen = new Set<number>([nfa.start]);
  for (let cursor = 0; cursor < queue.length; cursor += 1) {
    const state = queue[cursor];
    const outgoing: { to: number; symbol: string | null; codepoint: number | null }[] = [
      ...nfa.states[state].epsilon.map((to) => ({ to, symbol: null, codepoint: null })),
    ];
    for (const transition of nfa.states[state].transitions) {
      for (const symbol of alphabet) {
        if (contains(transition.charset, symbol.codePointAt(0)!)) {
          outgoing.push({ to: transition.to, symbol, codepoint: symbol.codePointAt(0)! });
        }
      }
    }
    for (const edge of outgoing) {
      if (seen.has(edge.to)) {
        continue;
      }
      seen.add(edge.to);
      parents.set(edge.to, { previous: state, symbol: edge.symbol });
      queue.push(edge.to);
      if (edge.to === target) {
        const symbols: string[] = [];
        let current = target;
        while (current !== nfa.start) {
          const parent = parents.get(current)!;
          if (parent.symbol !== null) {
            symbols.push(parent.symbol);
          }
          current = parent.previous;
        }
        return symbols.reverse();
      }
    }
  }
  return undefined;
}

export function findNfaLoops(nfa: Nfa): NfaLoop[] {
  const components = stronglyConnectedComponents(nfa);
  const loops: NfaLoop[] = [];
  for (const component of components) {
    const states = new Set(component);
    const internal: CharSet[] = [];
    for (const state of component) {
      for (const transition of nfa.states[state].transitions) {
        if (states.has(transition.to)) {
          internal.push(transition.charset);
        }
      }
    }
    if (internal.length === 0) {
      continue;
    }
    const loopCharset = union(...internal);
    loops.push({
      id: loops.length,
      states: [...component].sort((left, right) => left - right),
      charset: loopCharset,
    });
  }
  return loops;
}

function stronglyConnectedComponents(nfa: Nfa): number[][] {
  const indexByState = new Array<number>(nfa.states.length).fill(-1);
  const lowlink = new Array<number>(nfa.states.length).fill(0);
  const onStack = new Array<boolean>(nfa.states.length).fill(false);
  const stack: number[] = [];
  const components: number[][] = [];
  let nextIndex = 0;

  const visit = (state: number): void => {
    indexByState[state] = nextIndex;
    lowlink[state] = nextIndex;
    nextIndex += 1;
    stack.push(state);
    onStack[state] = true;

    const targets = [
      ...nfa.states[state].epsilon,
      ...nfa.states[state].transitions.map((transition) => transition.to),
    ];
    for (const target of targets) {
      if (indexByState[target] === -1) {
        visit(target);
        lowlink[state] = Math.min(lowlink[state], lowlink[target]);
      } else if (onStack[target]) {
        lowlink[state] = Math.min(lowlink[state], indexByState[target]);
      }
    }

    if (lowlink[state] === indexByState[state]) {
      const component: number[] = [];
      while (true) {
        const member = stack.pop()!;
        onStack[member] = false;
        component.push(member);
        if (member === state) {
          break;
        }
      }
      components.push(component);
    }
  };

  for (let state = 0; state < nfa.states.length; state += 1) {
    if (indexByState[state] === -1) {
      visit(state);
    }
  }
  return components;
}

export function findIdaWitnesses(nfa: Nfa): IdaWitness[] {
  const loops = findNfaLoops(nfa);
  const epsilonTargets = loops.map((loop) => {
    const targets = new Set<number>();
    for (const state of loop.states) {
      for (const target of epsilonClosure(nfa, [state])) {
        targets.add(target);
      }
    }
    return targets;
  });

  const witnesses: IdaWitness[] = [];
  for (let firstIndex = 0; firstIndex < loops.length; firstIndex += 1) {
    const first = loops[firstIndex];
    if (!canReachStartViaGraph(nfa, first.states)) {
      continue;
    }
    for (let secondIndex = 0; secondIndex < loops.length; secondIndex += 1) {
      if (firstIndex === secondIndex) {
        continue;
      }
      const second = loops[secondIndex];
      const sequential = second.states.some((state) => epsilonTargets[firstIndex].has(state));
      if (!sequential || !intersects(first.charset, second.charset)) {
        continue;
      }
      if (!second.states.some((state) => nfaCanReachAccept(nfa, state))) {
        continue;
      }
      witnesses.push({
        first,
        second,
        overlap: intersect(first.charset, second.charset),
      });
    }
  }
  witnesses.sort(
    (left, right) =>
      (firstCodepoint(left.overlap) ?? "").localeCompare(firstCodepoint(right.overlap) ?? "") ||
      left.first.id - right.first.id ||
      left.second.id - right.second.id,
  );
  return witnesses;
}

function canReachStartViaGraph(nfa: Nfa, targets: readonly number[]): boolean {
  const targetSet = new Set(targets);
  const seen = new Set<number>();
  const stack = [nfa.start];
  while (stack.length > 0) {
    const state = stack.pop()!;
    if (targetSet.has(state)) {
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

export function analyzeProduct(nfa: Nfa, options: ProductOptions = {}): ProductAnalysis {
  const graph = buildProductGraph(nfa, options);
  return {
    graph,
    eda: findEdaWitnesses(graph, { maxConfigurations: options.maxPumpConfigurations }),
    ida: findIdaWitnesses(nfa),
  };
}
