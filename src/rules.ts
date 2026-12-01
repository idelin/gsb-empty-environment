/**
 * Central catalog of dangerous keys, globals and escape primitives.
 */

/** Property keys that drive prototype-chain pollution / constructor escape. */
export const DANGEROUS_KEYS: ReadonlySet<string> = new Set([
  '__proto__',
  'prototype',
  'constructor',
]);

export const PROTO_KEY = '__proto__';
export const CONSTRUCTOR_KEY = 'constructor';
export const PROTOTYPE_KEY = 'prototype';

/** Globals whose direct/reference use is an escape primitive. */
export const FORBIDDEN_CONSTRUCTOR_GLOBALS: ReadonlySet<string> = new Set([
  'Function',
  'AsyncFunction',
  'GeneratorFunction',
]);

/** Callable escape globals detected in callee / alias position. */
export const FORBIDDEN_CALL_GLOBALS: ReadonlySet<string> = new Set([
  'eval',
  'Function',
  'AsyncFunction',
  'GeneratorFunction',
]);

/** Host-object / hijack globals that tenant rule scripts must not touch. */
export const SENSITIVE_GLOBAL_NAMES: ReadonlySet<string> = new Set([
  'globalThis',
  'window',
  'global',
  'self',
  'process',
  'require',
  'module',
  'exports',
  'Buffer',
  'Deno',
  'Bun',
  'document',
  'location',
  'navigator',
  'top',
  'parent',
  'frames',
  'importScripts',
  'WebAssembly',
]);

/** Globals whose mere reference is treated as an escape-capable primitive. */
export const ESCAPE_GLOBAL_NAMES: ReadonlySet<string> = new Set([
  'eval',
  'Function',
  'AsyncFunction',
  'GeneratorFunction',
  'Proxy',
  'Reflect',
]);

/** Members that form known sandbox-escape gadgets. */
export const ESCAPE_GADGET_MEMBERS: ReadonlySet<string> = new Set([
  'unscopables', // Symbol.unscopables — with() scope hijack helper
  'callee', // arguments.callee — function/stack chain
  'caller', // arguments.caller
]);

/** String fragments that commonly appear in `return this` escape payloads. */
export const GLOBAL_THIS_PAYLOAD_PATTERNS: readonly RegExp[] = [
  /return\s+this/,
  /return\s+globalThis/,
  /return\s+(?:window|global|self|process)/,
  /constructor\s*\.\s*constructor/,
];

export const ENGINE_NAME = 'gsb-js-security-reviewer';
export const ENGINE_VERSION = '1.0.0';

export function isDangerousKey(key: string): boolean {
  return DANGEROUS_KEYS.has(key);
}

export function isSensitiveGlobalName(name: string): boolean {
  return SENSITIVE_GLOBAL_NAMES.has(name) || ESCAPE_GLOBAL_NAMES.has(name);
}
