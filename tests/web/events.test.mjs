import test from 'node:test';
import assert from 'node:assert/strict';
import { createEventBus, connectEvents, backoffDelay } from '../../web/lib/events.js';

test('bus delivers by type and to * and unsubscribes', () => {
  const bus = createEventBus();
  const got = [];
  const off = bus.on('build.done', (e) => got.push(['t', e.buildId]));
  bus.on('*', (e) => got.push(['*', e.type]));
  bus.emit({ type: 'build.done', buildId: '1' });
  bus.emit({ type: 'file.changed' });
  off();
  bus.emit({ type: 'build.done', buildId: '2' });
  assert.deepEqual(got, [['t', '1'], ['*', 'build.done'], ['*', 'file.changed'], ['*', 'build.done']]);
});

test('a throwing handler does not stop the others', () => {
  const bus = createEventBus();
  let n = 0;
  const orig = console.error; console.error = () => {};
  bus.on('x', () => { throw new Error('boom'); });
  bus.on('x', () => n++);
  bus.emit({ type: 'x' });
  console.error = orig;
  assert.equal(n, 1);
});

test('once fires a single time; malformed events ignored', () => {
  const bus = createEventBus();
  let n = 0;
  bus.once('a', () => n++);
  bus.emit({ type: 'a' }); bus.emit({ type: 'a' }); bus.emit(null); bus.emit({});
  assert.equal(n, 1);
  assert.equal(bus.count('a'), 0);
});

test('backoff doubles and caps', () => {
  assert.deepEqual([0, 1, 2, 3, 10].map((a) => backoffDelay(a)), [250, 500, 1000, 2000, 5000]);
});

function fakeEnv() {
  const sockets = [];
  class FakeWS {
    constructor(url) { this.url = url; this.readyState = 0; this.sent = []; sockets.push(this); }
    send(d) { this.sent.push(d); }
    close() { this.readyState = 3; this.onclose?.(); }
    // test helpers
    _open() { this.readyState = 1; this.onopen?.(); }
    _msg(obj) { this.onmessage?.({ data: typeof obj === 'string' ? obj : JSON.stringify(obj) }); }
    _drop() { this.readyState = 3; this.onclose?.(); }
  }
  const timers = [];
  const setTimer = (fn, ms) => { const t = { fn, ms }; timers.push(t); return t; };
  const clearTimer = (t) => { const i = timers.indexOf(t); if (i >= 0) timers.splice(i, 1); };
  const runTimer = (pred = () => true) => { const i = timers.findIndex(pred); const [t] = timers.splice(i, 1); t.fn(); return t; };
  return { FakeWS, sockets, timers, setTimer, clearTimer, runTimer };
}

test('ws client parses messages, drops pong, reconnects with backoff, resets after open', () => {
  const env = fakeEnv();
  const bus = createEventBus();
  const seen = [], statuses = [];
  bus.on('*', (e) => seen.push(e.type));
  const conn = connectEvents({ url: 'ws://x/events', bus, WebSocketImpl: env.FakeWS,
    onStatus: (s) => statuses.push(s), setTimer: env.setTimer, clearTimer: env.clearTimer, pingMs: 1000 });
  assert.equal(env.sockets.length, 1);
  env.sockets[0]._open();
  env.sockets[0]._msg({ type: 'hello', version: 1 });
  env.sockets[0]._msg({ type: 'pong' });
  env.sockets[0]._msg('not json');
  // ping timer sends a ping
  env.runTimer((t) => t.ms === 1000);
  assert.deepEqual(env.sockets[0].sent.map((s) => JSON.parse(s).type), ['ping']);
  env.sockets[0]._drop();
  assert.equal(env.timers.filter((t) => t.ms === 1000).length, 0, 'ping timer cleared on close');
  const retry = env.runTimer();
  assert.equal(retry.ms, 250);
  assert.equal(env.sockets.length, 2);
  env.sockets[1]._drop(); // never opened: backoff grows
  assert.equal(env.runTimer().ms, 500);
  env.sockets[2]._open(); env.sockets[2]._drop();
  assert.equal(env.runTimer().ms, 250, 'attempts reset after a successful open');
  assert.deepEqual(seen, ['ws.open', 'hello', 'ws.close', 'ws.close', 'ws.open', 'ws.close']);
  assert.equal(statuses[0], 'connecting');
  conn.close();
  assert.equal(env.timers.length, 0);
});

test('close stops reconnecting', () => {
  const env = fakeEnv();
  const conn = connectEvents({ url: 'u', bus: createEventBus(), WebSocketImpl: env.FakeWS,
    setTimer: env.setTimer, clearTimer: env.clearTimer });
  env.sockets[0]._open();
  conn.close();
  assert.equal(env.sockets.length, 1);
  assert.equal(env.timers.length, 0);
});
