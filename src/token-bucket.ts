/**
 * 统一令牌桶：批处理中的每条子查询都在同一个桶上计费，
 * 杜绝“一个 HTTP 数组请求只计 1 次”的限流绕过。
 */
export interface TokenBucketOptions {
  /** 桶容量（突发上限），必须为正整数。 */
  capacity: number;
  /** 每秒补充令牌数，0 表示永不补充。 */
  refillPerSecond: number;
  /** 可注入时钟，便于测试。 */
  now?: () => number;
}

export class TokenBucket {
  private readonly capacity: number;
  private readonly refillPerSecond: number;
  private readonly clock: () => number;
  private tokens: number;
  private lastRefillAt: number;

  constructor(options: TokenBucketOptions) {
    if (!Number.isInteger(options.capacity) || options.capacity <= 0) {
      throw new TypeError('TokenBucket capacity must be a positive integer');
    }
    if (options.refillPerSecond < 0 || !Number.isFinite(options.refillPerSecond)) {
      throw new TypeError('TokenBucket refillPerSecond must be a non-negative finite number');
    }
    this.capacity = options.capacity;
    this.refillPerSecond = options.refillPerSecond;
    this.clock = options.now ?? (() => Date.now());
    this.tokens = options.capacity;
    this.lastRefillAt = this.clock();
  }

  private refill(now: number): void {
    const elapsedSeconds = (now - this.lastRefillAt) / 1000;
    if (elapsedSeconds > 0) {
      this.tokens = Math.min(
        this.capacity,
        this.tokens + elapsedSeconds * this.refillPerSecond,
      );
      this.lastRefillAt = now;
    }
  }

  /**
   * 原子尝试扣除 `cost` 个令牌；余额不足时不产生任何扣除。
   */
  tryTake(cost: number): boolean {
    if (!Number.isInteger(cost) || cost <= 0) {
      throw new TypeError('token cost must be a positive integer');
    }
    const now = this.clock();
    this.refill(now);
    if (this.tokens >= cost) {
      this.tokens -= cost;
      return true;
    }
    return false;
  }

  /** 当前可用令牌数（浮点，仅供观测/决策细节使用）。 */
  get available(): number {
    this.refill(this.clock());
    return this.tokens;
  }
}
