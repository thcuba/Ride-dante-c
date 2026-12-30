/**
 * Per-device priority scheduler adapted from NetAudio's request queue design.
 * Commands must not sit behind background reads, and only a bounded number of
 * requests may be in flight to one Dante device at a time.
 */

export const DEFAULT_MAX_IN_FLIGHT_PER_DEVICE = 4;
export const DEFAULT_MAX_QUEUED_PER_DEVICE = 64;

export type DeviceRequestPriority = 'high' | 'low';

export interface DeviceRequestQueueOptions {
  maxInFlightPerDevice?: number;
  maxQueuedPerDevice?: number;
  /** Injectable clock for deterministic tests. */
  now?: () => number;
}

export type DeviceRequestQueueErrorCode = 'queueFull' | 'timeout' | 'cancelled';

export class DeviceRequestQueueError extends Error {
  readonly code: DeviceRequestQueueErrorCode;

  constructor(code: DeviceRequestQueueErrorCode, message: string) {
    super(message);
    this.name = 'DeviceRequestQueueError';
    this.code = code;
  }
}

export interface DeviceRequestQueueEnqueueOptions {
  /** Defaults to `'low'`; interactive commands and writes use `'high'`. */
  priority?: DeviceRequestPriority;
  /**
   * Maximum time to wait for a slot. Time spent running is governed by the
   * caller's own operation timeout. Omitted means wait until started.
   */
  timeoutMs?: number;
  signal?: AbortSignal;
}

interface QueuedRequest<T = unknown> {
  task: () => Promise<T>;
  priority: DeviceRequestPriority;
  sequence: number;
  resolve: (value: T) => void;
  reject: (reason: unknown) => void;
  deadlineTimer?: ReturnType<typeof setTimeout>;
  detachAbort?: () => void;
  settled: boolean;
}

/**
 * FIFO within each priority, high priority selected first. Pending entries are
 * removed on timeout or abort so they never consume a slot later.
 */
export class DeviceRequestQueue {
  private readonly maxInFlight: number;
  private readonly maxQueued: number;
  private readonly now: () => number;
  private readonly inFlightByKey = new Map<string, number>();
  private readonly pendingByKey = new Map<string, QueuedRequest[]>();
  private nextSequence = 0;

  constructor(options: DeviceRequestQueueOptions = {}) {
    this.maxInFlight = Math.max(
      1,
      Math.floor(options.maxInFlightPerDevice ?? DEFAULT_MAX_IN_FLIGHT_PER_DEVICE)
    );
    this.maxQueued = Math.max(0, Math.floor(options.maxQueuedPerDevice ?? DEFAULT_MAX_QUEUED_PER_DEVICE));
    this.now = options.now ?? (() => Date.now());
  }

  get inFlightCount(): number {
    let total = 0;
    for (const count of this.inFlightByKey.values()) total += count;
    return total;
  }

  get queuedCount(): number {
    let total = 0;
    for (const pending of this.pendingByKey.values()) total += pending.length;
    return total;
  }

  inFlight(key: string): number {
    return this.inFlightByKey.get(key) ?? 0;
  }

  queued(key: string): number {
    return this.pendingByKey.get(key)?.length ?? 0;
  }

  enqueue<T>(
    key: string,
    task: () => Promise<T>,
    options: DeviceRequestQueueEnqueueOptions = {}
  ): Promise<T> {
    const { priority = 'low', timeoutMs, signal } = options;
    if (signal?.aborted) {
      return Promise.reject(new DeviceRequestQueueError('cancelled', `Cancelled before queuing for ${key}`));
    }
    if (timeoutMs !== undefined && timeoutMs <= 0) {
      return Promise.reject(new DeviceRequestQueueError('timeout', `Timed out before queuing for ${key}`));
    }
    const pending = this.pendingByKey.get(key) ?? [];
    if (pending.length >= this.maxQueued) {
      return Promise.reject(
        new DeviceRequestQueueError(
          'queueFull',
          `Request queue for ${key} is full (${this.maxQueued} waiting)`
        )
      );
    }

    return new Promise<T>((resolve, reject) => {
      const entry: QueuedRequest<T> = {
        task,
        priority,
        sequence: this.nextSequence++,
        resolve,
        reject,
        settled: false,
      };
      const removeEntry = () => {
        const list = this.pendingByKey.get(key);
        if (!list) return;
        const index = list.indexOf(entry as unknown as QueuedRequest);
        if (index !== -1) list.splice(index, 1);
        if (list.length === 0) this.pendingByKey.delete(key);
      };
      const releaseWaitResources = () => {
        if (entry.deadlineTimer) clearTimeout(entry.deadlineTimer);
        entry.detachAbort?.();
      };

      if (timeoutMs !== undefined) {
        entry.deadlineTimer = setTimeout(() => {
          if (entry.settled) return;
          entry.settled = true;
          removeEntry();
          releaseWaitResources();
          reject(new DeviceRequestQueueError('timeout', `Timed out waiting for a slot for ${key}`));
        }, timeoutMs);
        // Keep the deadline timer referenced: a caller awaiting the queued
        // request must stay alive until the timeout settles the promise.
      }
      if (signal) {
        const onAbort = () => {
          if (entry.settled) return;
          entry.settled = true;
          removeEntry();
          releaseWaitResources();
          reject(new DeviceRequestQueueError('cancelled', `Cancelled while waiting for ${key}`));
        };
        signal.addEventListener('abort', onAbort, { once: true });
        entry.detachAbort = () => signal.removeEventListener('abort', onAbort);
      }

      if (this.inFlight(key) < this.maxInFlight && pending.length === 0) {
        void this.run(key, entry as unknown as QueuedRequest);
        return;
      }
      if (!this.pendingByKey.has(key)) this.pendingByKey.set(key, pending);
      pending.push(entry as unknown as QueuedRequest);
      // A freed slot can appear while this entry was being prepared.
      this.dispatch(key);
    });
  }

  private async run(key: string, entry: QueuedRequest): Promise<void> {
    if (entry.deadlineTimer) clearTimeout(entry.deadlineTimer);
    entry.detachAbort?.();
    entry.deadlineTimer = undefined;
    entry.detachAbort = undefined;
    this.inFlightByKey.set(key, this.inFlight(key) + 1);
    try {
      const value = await entry.task();
      entry.settled = true;
      entry.resolve(value);
    } catch (error) {
      entry.settled = true;
      entry.reject(error);
    } finally {
      const remaining = this.inFlight(key) - 1;
      if (remaining > 0) this.inFlightByKey.set(key, remaining);
      else this.inFlightByKey.delete(key);
      this.dispatch(key);
    }
  }

  private dispatch(key: string): void {
    while (this.inFlight(key) < this.maxInFlight) {
      const pending = this.pendingByKey.get(key);
      if (!pending || pending.length === 0) return;
      let selectedIndex = -1;
      let selectedPriority: number = Infinity;
      for (let i = 0; i < pending.length; i++) {
        const rank = pending[i].priority === 'high' ? 0 : 1;
        if (rank < selectedPriority) {
          selectedIndex = i;
          selectedPriority = rank;
          if (rank === 0) break;
        }
      }
      if (selectedIndex === -1) return;
      const [next] = pending.splice(selectedIndex, 1);
      if (pending.length === 0) this.pendingByKey.delete(key);
      void this.run(key, next);
    }
  }
}
