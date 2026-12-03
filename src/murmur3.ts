/**
 * Standard 32-bit x86 MurmurHash3 (MurmurHash3_x86_32) implemented in pure
 * TypeScript with zero runtime dependencies.
 *
 * The implementation is a line-by-line port of the canonical reference
 * algorithm (aappleby/MurmurHash3) and operates on UTF-8 bytes, so its output
 * is byte-for-byte identical to the Go (`github.com/spaolacci/murmur3` /
 * `github.com/twmb/murmur3`) and Rust (`murmur3` crate) sidecar implementations
 * used by the flagd / OpenFeature ecosystem.
 *
 * All arithmetic is performed with 32-bit wrapping semantics (`Math.imul` and
 * `>>> 0`); the returned hash is an unsigned 32-bit integer in `[0, 2^32)`.
 */

/** Canonical seed used by the standard MurmurHash3 reference vectors. */
export const MURMUR3_DEFAULT_SEED = 0;

/** Size of the MurmurHash3 x86 32-bit digest space (2^32). */
export const MURMUR3_U32_MODULUS = 0x1_0000_0000;

const MURMUR3_C1 = 0xcc9e2d51;
const MURMUR3_C2 = 0x1b873593;
const MURMUR3_ROUND_CONSTANT = 0xe6546b64;
const MURMUR3_FINAL_MIX_1 = 0x85ebca6b;
const MURMUR3_FINAL_MIX_2 = 0xc2b2ae35;

/**
 * Encode a JavaScript string as UTF-8 bytes using the platform standard
 * `TextEncoder`. Unpaired surrogates are replaced with U+FFFD exactly as the
 * WHATWG UTF-8 encoder requires (and as Go's `[]byte(s)` / Rust
 * `String::as_bytes` do for valid Unicode strings).
 */
export function utf8Encode(input: string): Uint8Array {
  return new TextEncoder().encode(input);
}

/**
 * Normalize a supported hash input into a `Uint8Array` of raw bytes.
 * Strings are encoded as UTF-8; typed arrays / `ArrayBuffer` views are used
 * directly (only read).
 */
export function toBytes(
  input: string | Uint8Array | ArrayBuffer | ArrayBufferView | ArrayLike<number>,
): Uint8Array {
  if (typeof input === 'string') {
    return utf8Encode(input);
  }
  if (input instanceof Uint8Array) {
    return input;
  }
  if (input instanceof ArrayBuffer) {
    return new Uint8Array(input);
  }
  if (ArrayBuffer.isView(input)) {
    return new Uint8Array(input.buffer, input.byteOffset, input.byteLength);
  }
  if (Array.isArray(input)) {
    return Uint8Array.from(input);
  }
  if (input != null && typeof (input as ArrayLike<number>).length === 'number') {
    return Uint8Array.from(input as ArrayLike<number>);
  }
  throw new TypeError('murmur3: unsupported input type; expected string or byte array');
}

function rotl32(value: number, shift: number): number {
  return ((value << shift) | (value >>> (32 - shift))) >>> 0;
}

/**
 * Compute MurmurHash3 x86 32-bit over an explicit byte buffer.
 *
 * @param bytes raw input bytes (for string inputs prefer {@link murmur3X86_32})
 * @param seed  32-bit seed (coerced with `>>> 0`; defaults to the canonical 0)
 * @returns unsigned 32-bit hash in `[0, 0xFFFFFFFF]`
 */
export function murmur3X86_32Bytes(bytes: Uint8Array, seed: number = MURMUR3_DEFAULT_SEED): number {
  const data = bytes;
  const length = data.length;
  const blockCount = length >>> 2;
  let h1 = seed >>> 0;

  // Process full 4-byte little-endian blocks.
  for (let blockIndex = 0; blockIndex < blockCount; blockIndex += 1) {
    const offset = blockIndex * 4;
    let k1 =
      (data[offset] |
        (data[offset + 1] << 8) |
        (data[offset + 2] << 16) |
        (data[offset + 3] << 24)) >>>
      0;

    k1 = Math.imul(k1, MURMUR3_C1) >>> 0;
    k1 = rotl32(k1, 15);
    k1 = Math.imul(k1, MURMUR3_C2) >>> 0;

    h1 ^= k1;
    h1 = rotl32(h1, 13);
    h1 = (Math.imul(h1, 5) + MURMUR3_ROUND_CONSTANT) >>> 0;
  }

  // Process the remaining 0..3 tail bytes (little-endian).
  const tailOffset = blockCount * 4;
  const tailLength = length & 3;
  let k1 = 0;

  if (tailLength === 3) {
    k1 ^= data[tailOffset + 2] << 16;
  }
  if (tailLength >= 2) {
    k1 ^= data[tailOffset + 1] << 8;
  }
  if (tailLength >= 1) {
    k1 ^= data[tailOffset];
    k1 = Math.imul(k1, MURMUR3_C1) >>> 0;
    k1 = rotl32(k1, 15);
    k1 = Math.imul(k1, MURMUR3_C2) >>> 0;
    h1 ^= k1;
  }

  // Finalization mix.
  h1 ^= length;
  h1 ^= h1 >>> 16;
  h1 = Math.imul(h1, MURMUR3_FINAL_MIX_1) >>> 0;
  h1 ^= h1 >>> 13;
  h1 = Math.imul(h1, MURMUR3_FINAL_MIX_2) >>> 0;
  h1 ^= h1 >>> 16;

  return h1 >>> 0;
}

/**
 * Compute the standard MurmurHash3 x86 32-bit digest of a string (UTF-8) or
 * byte input. This is the cross-language canonical entry point used by the
 * fractional bucketing engine.
 *
 * @returns unsigned 32-bit hash (`number` in `[0, 2^32)`)
 */
export function murmur3X86_32(
  input: string | Uint8Array | ArrayBuffer | ArrayBufferView | ArrayLike<number>,
  seed: number = MURMUR3_DEFAULT_SEED,
): number {
  return murmur3X86_32Bytes(toBytes(input), seed);
}

/**
 * Signed 32-bit interpretation of {@link murmur3X86_32}, matching the value
 * returned by Python `mmh3.hash` (e.g. `murmur3Signed('foo') === -156908512`).
 */
export function murmur3X86_32Signed(
  input: string | Uint8Array | ArrayBuffer | ArrayBufferView | ArrayLike<number>,
  seed: number = MURMUR3_DEFAULT_SEED,
): number {
  return murmur3X86_32(input, seed) | 0;
}

/**
 * Render an unsigned hash as the canonical 8-digit lowercase hex string,
 * e.g. `0x248bfa47` for `murmur3X86_32('hello')`.
 */
export function murmur3Hex(hash: number): string {
  return `0x${(hash >>> 0).toString(16).padStart(8, '0')}`;
}

/**
 * Map an unsigned Murmur hash to a continuous percentage coordinate in
 * `[0, 100)` using full 32-bit resolution: `hash / 2^32 * 100`.
 *
 * This is the "fixed point between 0 and 1" coordinate used by the
 * normalized fractional slice algorithm; the last representable value is
 * strictly below 100.
 */
export function hashToPercent(hash: number): number {
  return ((hash >>> 0) / MURMUR3_U32_MODULUS) * 100;
}

/**
 * Reduce a hash to an integer bucket index in `[0, modulus)` via modulo.
 * Used by the classic `hash % 100` percent-bucket convention.
 */
export function murmur3Modulo(
  input: string | Uint8Array | ArrayBuffer | ArrayBufferView | ArrayLike<number>,
  modulus: number,
  seed: number = MURMUR3_DEFAULT_SEED,
): number {
  if (!Number.isInteger(modulus) || modulus <= 0) {
    throw new RangeError('murmur3Modulo: modulus must be a positive integer');
  }
  return murmur3X86_32(input, seed) % modulus;
}

/** Convenience alias matching common Go/Rust naming (`Sum32WithSeed`). */
export const murmur3Sum32WithSeed = murmur3X86_32;

/** Convenience alias for the default-seed standard hash. */
export const murmur3 = murmur3X86_32;
