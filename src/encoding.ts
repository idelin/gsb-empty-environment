const BASE64URL_ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

export function base64urlEncode(input: Uint8Array): string {
  let output = "";
  let index = 0;
  for (; index + 2 < input.length; index += 3) {
    const triple = (input[index] << 16) | (input[index + 1] << 8) | input[index + 2];
    output +=
      BASE64URL_ALPHABET[(triple >> 18) & 0x3f] +
      BASE64URL_ALPHABET[(triple >> 12) & 0x3f] +
      BASE64URL_ALPHABET[(triple >> 6) & 0x3f] +
      BASE64URL_ALPHABET[triple & 0x3f];
  }
  const remaining = input.length - index;
  if (remaining === 1) {
    const single = input[index] << 16;
    output +=
      BASE64URL_ALPHABET[(single >> 18) & 0x3f] +
      BASE64URL_ALPHABET[(single >> 12) & 0x3f];
  } else if (remaining === 2) {
    const pair = (input[index] << 16) | (input[index + 1] << 8);
    output +=
      BASE64URL_ALPHABET[(pair >> 18) & 0x3f] +
      BASE64URL_ALPHABET[(pair >> 12) & 0x3f] +
      BASE64URL_ALPHABET[(pair >> 6) & 0x3f];
  }
  return output;
}

export function base64urlDecode(input: string): Uint8Array {
  if (input.length === 0) {
    return new Uint8Array(0);
  }
  if (input.includes("=") || /[^A-Za-z0-9_-]/.test(input)) {
    throw new TypeError("invalid base64url encoding");
  }
  const bytes: number[] = [];
  let accumulator = 0;
  let bits = 0;
  for (const character of input) {
    const value = BASE64URL_ALPHABET.indexOf(character);
    if (value < 0) {
      throw new TypeError("invalid base64url encoding");
    }
    accumulator = (accumulator << 6) | value;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      bytes.push((accumulator >> bits) & 0xff);
    }
  }
  // A single leftover bit means the input was not a valid unpadded sequence.
  if (bits >= 6 || (accumulator & ((1 << bits) - 1)) !== 0) {
    throw new TypeError("invalid base64url encoding");
  }
  return Uint8Array.from(bytes);
}
