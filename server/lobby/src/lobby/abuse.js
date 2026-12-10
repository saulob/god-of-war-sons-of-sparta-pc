// In-memory abuse limits of the lobby. Nothing here is written to SQL: a limit that cost a write per hit would defeat
// its purpose.
export const PROTECTION = {
  sessionWindowMs: 10 * 60 * 1000,
  seenRefreshMs: 15 * 60 * 1000,
  rejectWindowMs: 10 * 60 * 1000,
  advertiseRefreshMs: 30 * 1000,
  hello: { burst: 12, perSecond: 1 / 15 },
  hostAccount: { burst: 6, perSecond: 1 / 20 },
  hostAddress: { burst: 20, perSecond: 1 / 6 },
  joinAccount: { burst: 20, perSecond: 1 / 5 },
  resumeAccount: { burst: 12, perSecond: 1 / 10 },
  inviteAccount: { burst: 20, perSecond: 1 / 3 },
  inviteAddress: { burst: 60, perSecond: 1 / 2 },
  raceAccount: { burst: 30, perSecond: 1 / 3 },
  raceRoom: { burst: 40, perSecond: 1 / 2 },
  leaderboardAll: { burst: 200, perSecond: 20 },
  leaderboardAccount: { burst: 20, perSecond: 1 },
  leaderboardAddress: { burst: 60, perSecond: 3 },
  pitReportAll: { burst: 200, perSecond: 2 },
  pitReportAccount: { burst: 10, perSecond: 1 / 30 },
  pitReportAddress: { burst: 30, perSecond: 1 / 10 },
  pitBind: { burst: 20, perSecond: 1 / 10 },
  refusedRequests: { burst: 30, perSecond: 1 / 2 },
  preHelloFrames: 4,
  trackedKeys: 4096,
};

export class RateLimiter {
  constructor(spec, maxKeys = PROTECTION.trackedKeys) {
    this.spec = spec;
    this.maxKeys = maxKeys;
    this.buckets = new Map();
  }

  tokens(key, now) {
    const [tokens, last] = this.buckets.get(key) ?? [this.spec.burst, now];
    return Math.min(this.spec.burst, tokens + (Math.max(0, now - last) / 1000) * this.spec.perSecond);
  }

  allows(key, now) {
    return this.tokens(key, now) >= 1;
  }

  take(key, now) {
    const tokens = this.tokens(key, now);
    if (tokens < 1) return false;
    this.buckets.delete(key);
    if (this.buckets.size >= this.maxKeys) this.prune(now);
    this.buckets.set(key, [tokens - 1, now]);
    return true;
  }

  // Idle keys are as good as new ones; if every key is busy the oldest go.
  prune(now) {
    for (const key of [...this.buckets.keys()]) {
      if (this.tokens(key, now) >= this.spec.burst) this.buckets.delete(key);
    }
    for (const key of this.buckets.keys()) {
      if (this.buckets.size < this.maxKeys) break;
      this.buckets.delete(key);
    }
  }
}
