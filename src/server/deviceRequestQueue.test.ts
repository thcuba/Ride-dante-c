import test from 'node:test';
import assert from 'node:assert/strict';
import {
  DEFAULT_MAX_IN_FLIGHT_PER_DEVICE,
  DeviceRequestQueue,
  DeviceRequestQueueError,
  type DeviceRequestPriority,
} from './deviceRequestQueue.ts';

function deferred<T = string>() {
  let resolve!: (value: T) => void;
  let reject!: (reason?: unknown) => void;
  const promise = new Promise<T>((res, rej) => {
    resolve = res;
    reject = rej;
  });
  return { promise, resolve, reject };
}

async function flushMicrotasks() {
  for (let i = 0; i < 4; i++) await Promise.resolve();
}

test('queue caps in-flight work per device at four and keeps FIFO within each priority', async () => {
  assert.equal(DEFAULT_MAX_IN_FLIGHT_PER_DEVICE, 4);
  const queue = new DeviceRequestQueue();
  const gates = Array.from({ length: 7 }, () => deferred());
  const started: number[] = [];
  const promises = gates.map((gate, index) =>
    queue.enqueue('10.0.0.1:4440', async () => {
      started.push(index);
      return gate.promise;
    })
  );
  await flushMicrotasks();
  assert.deepEqual(started, [0, 1, 2, 3]);
  assert.equal(queue.inFlight('10.0.0.1:4440'), 4);
  assert.equal(queue.queued('10.0.0.1:4440'), 3);
  assert.equal(queue.inFlightCount, 4);
  assert.equal(queue.queuedCount, 3);

  gates[1].resolve('ok');
  assert.equal(await promises[1], 'ok');
  await flushMicrotasks();
  assert.ok(started.includes(4) || started.length >= 5);
  assert.equal(queue.inFlight('10.0.0.1:4440'), 4);
  for (const gate of gates) gate.resolve('ok');
  assert.deepEqual(await Promise.all(promises), Array(7).fill('ok'));
  assert.equal(queue.inFlightCount, 0);
  assert.equal(queue.queuedCount, 0);
});

test('a high-priority command jumps queued low-priority reads without reordering equal priorities', async () => {
  const queue = new DeviceRequestQueue({ maxInFlightPerDevice: 1 });
  const blocker = deferred();
  const order: string[] = [];
  const first = queue.enqueue('10.0.0.7:4440', async () => {
    order.push('blocker');
    return blocker.promise;
  }, { priority: 'high' });
  const enqueue = (name: string, priority: DeviceRequestPriority) =>
    queue.enqueue('10.0.0.7:4440', async () => {
      order.push(name);
      return name;
    }, { priority });
  const readA = enqueue('readA', 'low');
  const readB = enqueue('readB', 'low');
  const commandA = enqueue('commandA', 'high');
  const commandB = enqueue('commandB', 'high');
  const readC = enqueue('readC', 'low');
  await flushMicrotasks();
  assert.deepEqual(order, ['blocker']);
  blocker.resolve('done');
  await first;
  await Promise.all([readA, readB, commandA, commandB, readC]);
  assert.deepEqual(order, ['blocker', 'commandA', 'commandB', 'readA', 'readB', 'readC']);
});

test('rejections and thrown tasks release slots and propagate their reason', async () => {
  const queue = new DeviceRequestQueue({ maxInFlightPerDevice: 1 });
  const failing = deferred();
  const tasksStarted: string[] = [];
  const rejected = queue.enqueue('10.0.0.8:4440', () => failing.promise);
  const zero = queue.enqueue('10.0.0.8:4440', async () => {
    throw new Error('boom');
  });
  const next = queue.enqueue('10.0.0.8:4440', async () => {
    tasksStarted.push('next');
    return 'recovered';
  });
  failing.reject(new Error('socket error'));
  await assert.rejects(rejected, /socket error/);
  await assert.rejects(zero, /boom/);
  assert.equal(await next, 'recovered');
  assert.deepEqual(tasksStarted, ['next']);
  assert.equal(queue.inFlightCount, 0);
});

test('queued timeouts and aborts remove work without ever starting it', async () => {
  const queue = new DeviceRequestQueue({ maxInFlightPerDevice: 1 });
  const blocker = deferred();
  const running = queue.enqueue('10.0.0.9:8700', () => blocker.promise);
  let startedTimedOut = false;
  const timedOut = queue.enqueue('10.0.0.9:8700', async () => {
    startedTimedOut = true;
  }, { timeoutMs: 15 });
  await assert.rejects(timedOut, (err: unknown) =>
    err instanceof DeviceRequestQueueError && err.code === 'timeout'
  );
  assert.equal(queue.queued('10.0.0.9:8700'), 0);

  const controller = new AbortController();
  let startedAborted = false;
  const aborted = queue.enqueue('10.0.0.9:8700', async () => {
    startedAborted = true;
  }, { signal: controller.signal });
  controller.abort();
  await assert.rejects(aborted, (err: unknown) =>
    err instanceof DeviceRequestQueueError && err.code === 'cancelled'
  );
  assert.equal(queue.queued('10.0.0.9:8700'), 0);

  blocker.resolve('finished');
  assert.equal(await running, 'finished');
  await flushMicrotasks();
  assert.equal(startedTimedOut, false);
  assert.equal(startedAborted, false);
  assert.equal(queue.inFlightCount, 0);

  const alreadyAborted = new AbortController();
  alreadyAborted.abort();
  await assert.rejects(
    queue.enqueue('10.0.0.9:8700', async () => 'never', { signal: alreadyAborted.signal }),
    (err: unknown) => err instanceof DeviceRequestQueueError && err.code === 'cancelled'
  );
});

test('destinations are isolated and full queues reject before consuming a slot', async () => {
  const queue = new DeviceRequestQueue({ maxInFlightPerDevice: 1, maxQueuedPerDevice: 1 });
  const gateA = deferred();
  const order: string[] = [];
  const a1 = queue.enqueue('10.0.0.10:4440', () => gateA.promise, { priority: 'low' });
  const a2 = queue.enqueue('10.0.0.10:4440', async () => {
    order.push('a2');
  });
  await assert.rejects(
    queue.enqueue('10.0.0.10:4440', async () => 'overflow'),
    (err: unknown) => err instanceof DeviceRequestQueueError && err.code === 'queueFull'
  );
  // Same IP but a different port is an independent destination.
  const b1 = queue.enqueue('10.0.0.10:8700', async () => {
    order.push('b1');
    return 'b done';
  });
  assert.equal(await b1, 'b done');
  assert.deepEqual(order, ['b1']);
  gateA.resolve('a done');
  assert.equal(await a1, 'a done');
  await a2;
  assert.deepEqual(order, ['b1', 'a2']);
  assert.equal(queue.inFlightCount, 0);
  assert.equal(queue.queuedCount, 0);
});
