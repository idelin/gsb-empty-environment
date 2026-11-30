import { createHash } from 'node:crypto';

const SHA256_HEX_RE = /^[0-9a-f]{64}$/;

/** 计算查询原文的 SHA-256 十六进制摘要（小写）。 */
export function sha256Hex(input: string): string {
  return createHash('sha256').update(input, 'utf8').digest('hex');
}

/** 严格校验是否为 64 位十六进制 SHA-256（大小写不敏感）。 */
export function isSha256Hex(value: unknown): value is string {
  return typeof value === 'string' && SHA256_HEX_RE.test(value.toLowerCase());
}

/** 常量时间比较两个十六进制摘要，避免计时侧信道。 */
export function safeEqualHex(a: string, b: string): boolean {
  const bufA = Buffer.from(a.toLowerCase(), 'hex');
  const bufB = Buffer.from(b.toLowerCase(), 'hex');
  if (bufA.length !== bufB.length) {
    return false;
  }
  return bufA.equals(bufB);
}
