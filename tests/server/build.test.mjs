// Acceptance: editing a file through the API triggers a wasm build event over the WebSocket.
// Also: disk edits (fs.watch), diagnostics parsing, last-good artifacts, coalescing, esp32 build.
import { test, before, after } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { startServer, sleep } from './helpers.mjs';
import { parseDiagnosticLine } from '../../server/builds.mjs';

let s, ev, buildLog;
before(async () => {
  s = await startServer({ env: { FAKE_BUILD_LOG: '' } });
  buildLog = path.join(s.tmp, 'builds.log');
  ev = await s.events();
});
after(async () => { await s?.stop(); });

const MAIN = '/api/projects/hello/files/main.cpp';
const good = (tag) => `#include "e32.h"\n// ${tag}\nvoid app_init(void) {}\nvoid app_frame(uint32_t) {}\n`;

test('hello event on connect', async () => {
  const h = await ev.waitFor((e) => e.type === 'hello');
  assert.equal(h.version, 1);
  assert.equal(h.settings.autoBuild, true);
  assert.equal(typeof h.ts, 'number');
  ev.ws.send(JSON.stringify({ type: 'ping' }));
  await ev.waitFor((e) => e.type === 'pong');
});

test('ACCEPT: API edit -> file.changed + build.start/log/done with parsed diagnostic', async () => {
  ev.clear();
  const r = await s.api('PUT', MAIN, '#include "e32.h"\nvoid app_init(void) {\n    oops(); // BUILD_ERROR\n}\n');
  assert.equal(r.status, 200);
  const fc = await ev.waitFor((e) => e.type === 'file.changed' && e.path === 'main.cpp');
  assert.equal(fc.project, 'hello');
  assert.equal(fc.source, 'api');
  const start = await ev.waitFor((e) => e.type === 'build.start' && e.project === 'hello');
  assert.equal(start.target, 'wasm');
  assert.equal(start.reason, 'auto');
  assert.equal(start.board, 'fnk0114s');
  const done = await ev.waitFor((e) => e.type === 'build.done' && e.buildId === start.buildId, 10_000);
  const logs = ev.events.filter((e) => e.type === 'build.log' && e.buildId === start.buildId);
  assert.ok(logs.some((l) => l.stream === 'stdout' && l.line === 'em++ main.cpp'), JSON.stringify(logs));
  assert.ok(logs.some((l) => l.stream === 'stderr' && /error: use of undeclared/.test(l.line)));
  assert.equal(done.ok, false);
  assert.equal(done.target, 'wasm');
  assert.equal(done.wasmUrl, undefined);
  assert.deepEqual(done.diagnostics[0], { file: 'main.cpp', line: 3, col: 5, severity: 'error', message: "use of undeclared identifier 'oops'" });
  assert.deepEqual(done.diagnostics[1], { file: '/opt/emsdk/system/include/foo.h', line: 10, col: 2, severity: 'note', message: 'declared here' });
  // The API write produced exactly one file.changed (the watcher's echo is suppressed).
  await sleep(600);
  assert.equal(ev.events.filter((e) => e.type === 'file.changed' && e.path === 'main.cpp').length, 1);
});

test('successful build publishes the artifact; failures keep the last good one', async () => {
  ev.clear();
  await s.api('PUT', MAIN, good('v1 BUILD_WARN'));
  const done = await ev.waitFor((e) => e.type === 'build.done' && e.ok === true, 10_000);
  assert.match(done.wasmUrl, /^\/artifacts\/hello\/fnk0114s\/app\.wasm\?b=\d+$/);
  assert.equal(done.wasmUrl.split('b=')[1], done.buildId);
  assert.deepEqual(done.diagnostics, [{ file: 'main.cpp', line: 1, col: 1, severity: 'warning', message: 'something odd [-Wfake]' }]);
  let a = await s.raw('GET', done.wasmUrl);
  assert.equal(a.status, 200);
  assert.equal(a.headers.get('content-type'), 'application/wasm');
  assert.deepEqual([...new Uint8Array(await a.arrayBuffer())].slice(0, 4), [0, 0x61, 0x73, 0x6d]);
  a = await s.raw('GET', '/artifacts/hello/fnk0114s/app.js');
  assert.equal(a.status, 200);
  assert.match(await a.text(), /glue/);

  // Explicit API build with an error: ok false, artifact unchanged.
  fs.writeFileSync(path.join(s.examples, 'hello/main.cpp'), '// BUILD_ERROR\n');
  await sleep(50);
  await s.api('PUT', '/api/settings', { autoBuild: false });
  const r = await s.api('POST', '/api/build/wasm', { project: 'hello' });
  assert.equal(r.status, 200);
  assert.equal(r.body.ok, false);
  assert.equal(r.body.wasmUrl, undefined);
  assert.equal(r.body.diagnostics[0].file, 'main.cpp');
  assert.equal((await s.raw('GET', '/artifacts/hello/fnk0114s/app.wasm')).status, 200);
  await s.api('PUT', '/api/settings', { autoBuild: true });
});

test('POST /api/build/wasm response shape; unknown project/board', async () => {
  await s.api('PUT', '/api/settings', { autoBuild: false });
  fs.writeFileSync(path.join(s.examples, 'hello/main.cpp'), good('v2'));
  const r = await s.api('POST', '/api/build/wasm', { project: 'hello', board: 'fnk0114s' });
  assert.equal(r.body.ok, true);
  for (const k of ['buildId', 'target', 'project', 'board', 'durationMs', 'wasmUrl', 'diagnostics']) assert.ok(k in r.body, k);
  assert.equal(typeof r.body.buildId, 'string');
  const start = ev.events.find((e) => e.type === 'build.start' && e.buildId === r.body.buildId);
  assert.equal(start.reason, 'api');
  assert.equal((await s.api('POST', '/api/build/wasm', { project: 'nope' })).status, 404);
  assert.equal((await s.api('POST', '/api/build/wasm', { project: 'hello', board: 'nope' })).status, 404);
  assert.equal((await s.api('POST', '/api/build/wasm', {})).status, 400);
  await s.api('PUT', '/api/settings', { autoBuild: true });
});

test('concurrent build requests coalesce into one follow-up build', async () => {
  await s.api('PUT', '/api/settings', { autoBuild: false });
  // Restart with a slow fake build so requests overlap.
  const slow = await startServer({ env: { FAKE_BUILD_DELAY_MS: '400', FAKE_BUILD_LOG: path.join(s.tmp, 'slow.log') } });
  try {
    await slow.api('PUT', '/api/settings', { autoBuild: false });
    const p1 = slow.api('POST', '/api/build/wasm', { project: 'hello' });
    await sleep(100);
    const rest = [1, 2, 3].map(() => slow.api('POST', '/api/build/wasm', { project: 'hello' }));
    const [r1, ...rs] = await Promise.all([p1, ...rest]);
    assert.equal(r1.body.ok, true);
    const ids = new Set(rs.map((r) => r.body.buildId));
    assert.equal(ids.size, 1, 'the three overlapping requests share one follow-up build');
    assert.notEqual([...ids][0], r1.body.buildId);
    const lines = fs.readFileSync(path.join(s.tmp, 'slow.log'), 'utf8').trim().split('\n');
    assert.equal(lines.length, 2);
  } finally {
    await slow.stop();
    await s.api('PUT', '/api/settings', { autoBuild: true });
  }
});

test('disk edit -> file.changed (source disk) + auto build', async () => {
  await sleep(300);
  ev.clear();
  fs.writeFileSync(path.join(s.examples, 'hello/main.cpp'), good('from disk'));
  const fc = await ev.waitFor((e) => e.type === 'file.changed' && e.path === 'main.cpp');
  assert.equal(fc.source, 'disk');
  assert.equal(typeof fc.mtime, 'number');
  const start = await ev.waitFor((e) => e.type === 'build.start' && e.reason === 'auto');
  const done = await ev.waitFor((e) => e.type === 'build.done' && e.buildId === start.buildId, 10_000);
  assert.equal(done.ok, true);

  ev.clear();
  fs.writeFileSync(path.join(s.examples, 'hello/notes.txt'), 'not a source file');
  await ev.waitFor((e) => e.type === 'file.changed' && e.path === 'notes.txt' && e.source === 'disk');
  fs.unlinkSync(path.join(s.examples, 'hello/notes.txt'));
  const del = await ev.waitFor((e) => e.type === 'file.changed' && e.path === 'notes.txt' && e.deleted === true);
  assert.equal(del.source, 'disk');
  await sleep(400);
  assert.ok(!ev.events.some((e) => e.type === 'build.start'), 'non-source changes do not build');

  // Hidden files and build/ are ignored by the watcher.
  fs.writeFileSync(path.join(s.examples, 'hello/.hidden.cpp'), 'x');
  await sleep(400);
  assert.ok(!ev.events.some((e) => e.type === 'file.changed' && e.path.includes('hidden')));
});

test('API delete emits file.changed deleted once', async () => {
  await s.api('PUT', '/api/projects/hello/files/tmp.txt', 'x');
  await sleep(300);
  ev.clear();
  await s.api('DELETE', '/api/projects/hello/files/tmp.txt');
  await ev.waitFor((e) => e.type === 'file.changed' && e.path === 'tmp.txt' && e.deleted);
  await sleep(500);
  const all = ev.events.filter((e) => e.type === 'file.changed' && e.path === 'tmp.txt');
  assert.equal(all.length, 1);
  assert.equal(all[0].source, 'api');
});

test('esp32 build returns size and streams build events', async () => {
  ev.clear();
  const r = await s.api('POST', '/api/build/esp32', { project: 'hello' });
  assert.equal(r.status, 200);
  assert.equal(r.body.ok, true);
  assert.equal(r.body.target, 'esp32');
  assert.deepEqual(r.body.size, { flash: 1000, flashMax: 2000, ram: 300, ramMax: 400 });
  assert.equal(r.body.wasmUrl, undefined);
  assert.ok(ev.events.some((e) => e.type === 'build.log' && e.buildId === r.body.buildId && e.line === 'Compiling sketch...'));
  assert.ok(fs.existsSync(path.join(s.cache, 'esp32/hello/fnk0114s')));
});

test('diagnostic parser', () => {
  const pd = '/tmp/proj';
  assert.deepEqual(parseDiagnosticLine('/tmp/proj/src/a.cpp:7:12: fatal error: x.h: No such file', { projectDir: pd }),
    { file: 'src/a.cpp', line: 7, col: 12, severity: 'error', message: 'x.h: No such file' });
  assert.deepEqual(parseDiagnosticLine('\x1b[1mmain.cpp:2:3: \x1b[0;1;35mwarning: \x1b[0munused [-Wunused]', {}),
    { file: 'main.cpp', line: 2, col: 3, severity: 'warning', message: 'unused [-Wunused]' });
  assert.equal(parseDiagnosticLine('    3 |     oops();', {}), null);
  assert.equal(parseDiagnosticLine('em++ -O2 main.cpp', {}), null);
  assert.deepEqual(parseDiagnosticLine('main.cpp:9: error: no col', {}), { file: 'main.cpp', line: 9, col: 1, severity: 'error', message: 'no col' });
});
