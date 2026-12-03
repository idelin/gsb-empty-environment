/**
 * Feature governance engine — public entry point.
 *
 * Pure standard-library TypeScript:
 *   - MurmurHash3 x86 32-bit (UTF-8, seedable) + fractional weight bucketing
 *   - SemVer 2.0 comparator and `sem_ver` range operator (`= != < <= > >= ^ ~`)
 *   - Nested JsonLogic-style evaluator (`if/and/or/!/in/starts_with/ends_with`,
 *     `var`, `sem_ver`, `fractional`) with shared `$ref` fragments and cycle
 *     protection
 *   - Strict variant type validation with safe default fallback and Reason
 */

export * from './murmur3.js';
export * from './semver.js';
export * from './fractional.js';
export * from './rules.js';
export * from './resolve.js';
