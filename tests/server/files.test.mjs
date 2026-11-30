// Projects, files, path confinement, ETag, boards, settings, static paths.
import { test, before, after } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import http from 'node:http';
import { startServer } from './helpers.mjs';

let s;
before(async () => { s = await startServer({ env: { E32_WASM_BUILD_SCRIPT: '/nonexistent/build.mjs' } }); await s.api('PUT', '/api/settings', { autoBuild: false }); });
after(async () => { await s?.stop(); });

/** Raw HTTP request without URL normalization (fetch would collapse `..`). */
function rawRequest(p, { method = 'GET', headers = {}, body } = {}) {
  const u = new URL(s.url);
  return new Promise((resolve, reject) => {
    const req = http.request({ host: u.hostname, port: u.port, path: p, method, headers }, (res) => {
      let d = '';
      res.on('data', (c) => { d += c; });
      res.on('end', () => { let j; try { j = JSON.parse(d); } catch { j = d; } resolve({ status: res.statusCode, body: j }); });
    });
    req.on('error', reject);
    req.end(body);
  });
}

test('health reports version and tools', async () => {
  const r = await s.api('GET', '/api/health');
  assert.equal(r.status, 200);
  assert.equal(r.body.ok, true);
  assert.equal(r.body.version, 1);
  for (const k of ['emcc', 'arduinoCli', 'claude']) assert.equal(typeof r.body.tools[k], 'boolean');
});

test('projects list and detail', async () => {
  const r = await s.api('GET', '/api/projects');
  assert.equal(r.status, 200);
  assert.deepEqual(r.body.find((p) => p.name === 'hello'), { name: 'hello', root: 'examples', board: 'fnk0114s' });
  const d = await s.api('GET', '/api/projects/hello');
  assert.equal(d.status, 200);
  assert.equal(d.body.root, 'examples');
  assert.ok(d.body.files.some((f) => f.path === 'main.cpp' && f.size > 0 && typeof f.mtime === 'number'));
  assert.equal((await s.api('GET', '/api/projects/nope')).status, 404);
  assert.equal((await s.api('GET', '/api/projects/Bad%20Name')).body.code, 'BAD_REQUEST');
});

test('files CRUD with nested paths, hidden files and build/ not listed', async () => {
  let r = await s.api('PUT', '/api/projects/hello/files/src/util.h', '#pragma once\n');
  assert.equal(r.status, 200);
  assert.equal(r.body.path, 'src/util.h');
  assert.equal(r.body.size, 13);
  r = await s.raw('GET', '/api/projects/hello/files/src/util.h');
  assert.equal(r.status, 200);
  assert.equal(await r.text(), '#pragma once\n');
  assert.match(r.headers.get('etag'), /^"\d+-13"$/);
  fs.mkdirSync(path.join(s.examples, 'hello/build'), { recursive: true });
  fs.writeFileSync(path.join(s.examples, 'hello/build/x.o'), 'x');
  fs.writeFileSync(path.join(s.examples, 'hello/.secret'), 'x');
  r = await s.api('GET', '/api/projects/hello/files');
  const paths = r.body.map((f) => f.path);
  assert.deepEqual(paths, [...paths].sort());
  assert.ok(paths.includes('src/util.h') && paths.includes('main.cpp'));
  assert.ok(!paths.some((p) => p.startsWith('build/') || p.startsWith('.')));

  r = await s.api('POST', '/api/projects/hello/rename', { from: 'src/util.h', to: 'inc/util2.h' });
  assert.deepEqual(r.body, { ok: true });
  assert.equal((await s.api('GET', '/api/projects/hello/files/src/util.h')).status, 404);
  assert.equal((await s.raw('GET', '/api/projects/hello/files/inc/util2.h')).status, 200);
  r = await s.api('POST', '/api/projects/hello/rename', { from: 'inc/util2.h', to: 'main.cpp' });
  assert.equal(r.status, 409);
  assert.equal(r.body.code, 'CONFLICT');
  r = await s.api('POST', '/api/projects/hello/rename', { from: 'inc/util2.h', to: '../escape.h' });
  assert.equal(r.body.code, 'PATH_OUTSIDE_PROJECT');

  r = await s.api('DELETE', '/api/projects/hello/files/inc/util2.h');
  assert.deepEqual(r.body, { ok: true });
  assert.equal((await s.api('GET', '/api/projects/hello/files/inc/util2.h')).status, 404);
  assert.equal((await s.api('DELETE', '/api/projects/hello/files/inc/util2.h')).status, 404);
});

test('ETag / If-Match conflict', async () => {
  await s.api('PUT', '/api/projects/hello/files/etag.txt', 'one');
  const g = await s.raw('GET', '/api/projects/hello/files/etag.txt');
  const etag = g.headers.get('etag');
  await g.text();
  let r = await s.api('PUT', '/api/projects/hello/files/etag.txt', 'two!', { 'If-Match': etag });
  assert.equal(r.status, 200, JSON.stringify(r.body));
  const etag2 = r.headers.get('etag');
  assert.notEqual(etag2, etag);
  r = await s.api('PUT', '/api/projects/hello/files/etag.txt', 'three', { 'If-Match': etag }); // stale
  assert.equal(r.status, 409);
  assert.equal(r.body.code, 'CONFLICT');
  assert.equal(await (await s.raw('GET', '/api/projects/hello/files/etag.txt')).text(), 'two!');
  r = await s.api('PUT', '/api/projects/hello/files/missing.txt', 'x', { 'If-Match': etag2 });
  assert.equal(r.status, 409);
  await s.api('DELETE', '/api/projects/hello/files/etag.txt');
});

test('path traversal and escapes are rejected', async () => {
  const bad = [
    '/api/projects/hello/files/../../../etc/passwd',
    '/api/projects/hello/files/%2e%2e/%2e%2e/etc/passwd',
    '/api/projects/hello/files/src/..%2F..%2F..%2Fetc%2Fpasswd',
    '/api/projects/hello/files/%2Fetc%2Fpasswd',
    '/api/projects/hello/files/a%00b',
    '/api/projects/hello/files/a%5C..%5Cb',
  ];
  for (const p of bad) {
    for (const method of ['GET', 'PUT', 'DELETE']) {
      const r = await rawRequest(p, { method, body: method === 'PUT' ? 'x' : undefined });
      assert.equal(r.status, 400, `${method} ${p} -> ${r.status}`);
      assert.equal(r.body.code, 'PATH_OUTSIDE_PROJECT', `${method} ${p}`);
    }
  }
  // Symlinks that leave the project: a directory link and a file link.
  const outsideDir = path.join(s.tmp, 'outside');
  fs.mkdirSync(outsideDir, { recursive: true });
  fs.writeFileSync(path.join(outsideDir, 'secret.txt'), 'secret');
  fs.symlinkSync(outsideDir, path.join(s.examples, 'hello/linkdir'));
  fs.symlinkSync(path.join(outsideDir, 'secret.txt'), path.join(s.examples, 'hello/link.txt'));
  for (const p of ['linkdir/secret.txt', 'link.txt', 'linkdir/new.txt']) {
    for (const method of ['GET', 'PUT', 'DELETE']) {
      const r = await rawRequest(`/api/projects/hello/files/${p}`, { method, body: method === 'PUT' ? 'pwned' : undefined });
      assert.equal(r.body.code, 'PATH_OUTSIDE_PROJECT', `${method} ${p}`);
    }
  }
  assert.equal(fs.readFileSync(path.join(outsideDir, 'secret.txt'), 'utf8'), 'secret');
  assert.ok(!fs.existsSync(path.join(outsideDir, 'new.txt')));
  const r = await s.api('GET', '/api/projects/hello/files');
  assert.ok(!r.body.some((f) => f.path.startsWith('linkdir') || f.path === 'link.txt'));
  fs.unlinkSync(path.join(s.examples, 'hello/linkdir'));
  fs.unlinkSync(path.join(s.examples, 'hello/link.txt'));
  // Project name traversal.
  assert.notEqual((await rawRequest('/api/projects/..%2F..%2Fetc/files/passwd')).status, 200);
});

test('create project from template', async () => {
  let r = await s.api('POST', '/api/projects', { name: 'mygame' });
  assert.equal(r.status, 201);
  assert.deepEqual(r.body, { name: 'mygame', root: 'projects' });
  assert.ok(fs.existsSync(path.join(s.projects, 'mygame/main.cpp')));
  assert.deepEqual(JSON.parse(fs.readFileSync(path.join(s.projects, 'mygame/e32.json'), 'utf8')), { name: 'mygame', board: 'fnk0114s' });
  r = await s.api('GET', '/api/projects');
  assert.deepEqual(r.body.find((p) => p.name === 'mygame'), { name: 'mygame', root: 'projects', board: 'fnk0114s' });
  assert.equal((await s.api('POST', '/api/projects', { name: 'mygame' })).status, 409);
  assert.equal((await s.api('POST', '/api/projects', { name: 'hello' })).status, 409); // unique across roots
  assert.equal((await s.api('POST', '/api/projects', { name: 'Bad Name' })).body.code, 'BAD_REQUEST');
  assert.equal((await s.api('POST', '/api/projects', { name: 'x2', from: 'nope' })).status, 404);
  assert.equal((await s.api('POST', '/api/projects', { name: 'x3', board: 'nope' })).status, 404);
  r = await s.api('PUT', '/api/projects/mygame/files/extra.cpp', 'int x;');
  assert.equal(r.status, 200);
});

test('boards', async () => {
  const r = await s.api('GET', '/api/boards');
  assert.deepEqual(r.body.find((b) => b.id === 'fnk0114s'), { id: 'fnk0114s', name: 'Freenove FNK0114S', target: 'esp32', verified: false, display: { width: 480, height: 320 } });
  assert.equal(r.body.find((b) => b.id === 'uno-q')?.target, 'linux');
  assert.ok(!r.body.some((b) => b.id === 'schema'));
  const b = await s.api('GET', '/api/boards/fnk0114s');
  assert.equal(b.body.upload_speed, 460800);
  assert.equal((await s.api('GET', '/api/boards/nope')).status, 404);
  assert.equal((await s.api('GET', '/api/boards/schema')).status, 404);
});

test('settings', async () => {
  let r = await s.api('GET', '/api/settings');
  assert.deepEqual(Object.keys(r.body).sort(), ['autoBuild', 'board', 'debounceMs']);
  r = await s.api('PUT', '/api/settings', { debounceMs: 300 });
  assert.equal(r.body.debounceMs, 300);
  assert.equal(r.body.autoBuild, false);
  assert.equal((await s.api('PUT', '/api/settings', { debounceMs: 'x' })).status, 400);
  assert.equal((await s.api('PUT', '/api/settings', { board: 'nope' })).status, 404);
  await s.api('PUT', '/api/settings', { debounceMs: 150 });
});

test('static paths', async () => {
  let r = await s.raw('GET', '/hal/include/e32.h');
  assert.equal(r.status, 200);
  assert.match(await r.text(), /app_frame/);
  r = await s.raw('GET', '/boards/fnk0114s.json');
  assert.equal(r.status, 200);
  assert.equal((await r.json()).id, 'fnk0114s');
  r = await s.raw('GET', '/vendor/monaco/vs/loader.js');
  assert.equal(r.status, 200);
  await r.text();
  r = await s.raw('GET', '/');
  assert.equal(r.status, 200);
  assert.match(r.headers.get('content-type'), /text\/html/);
  await r.text();
  assert.equal((await rawRequest('/runtime/../server/index.mjs')).status, 404);
  assert.equal((await rawRequest('/boards/%2e%2e/package.json')).status, 404);
  assert.equal((await rawRequest('/hal/wasm/build_app.mjs')).status, 404);
  assert.equal((await s.raw('GET', '/artifacts/hello/fnk0114s/app.wasm')).status, 404);
});

test('foreign Host / Origin are refused', async () => {
  assert.equal((await rawRequest('/api/projects', { headers: { Host: 'evil.example:80' } })).status, 403);
  const r = await rawRequest('/api/projects/hello/files/x.txt', { method: 'PUT', headers: { Origin: 'http://evil.example' }, body: 'x' });
  assert.equal(r.status, 403);
});

test('chat routes return 503 TOOL_MISSING without the chat module', async () => {
  const r = await s.api('POST', '/api/chat', { project: 'hello', message: 'hi' });
  assert.equal(r.status, 503);
  assert.equal(r.body.code, 'TOOL_MISSING');
  assert.equal((await s.api('GET', '/api/chat/sessions?project=hello')).status, 503);
});

test('wasm build without the build script -> 503 TOOL_MISSING', async () => {
  const r = await s.api('POST', '/api/build/wasm', { project: 'hello' });
  assert.equal(r.status, 503);
  assert.equal(r.body.code, 'TOOL_MISSING');
});
