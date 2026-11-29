// Chat routing through a fake chat module (server/API.md "Chat module" seam).
import { test, before, after } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { startServer, FIX } from './helpers.mjs';

let s, ev;
before(async () => {
  s = await startServer({ env: { E32_CHAT_MODULE: path.join(FIX, 'fake_chat.mjs') } });
  await s.api('PUT', '/api/settings', { autoBuild: false });
  ev = await s.events();
});
after(async () => { await s?.stop(); });

test('health reports chat available', async () => {
  assert.equal((await s.api('GET', '/api/health')).body.tools.chat, true);
});

test('POST /api/chat starts a run and streams events; second run is BUSY; stop works', async () => {
  const r = await s.api('POST', '/api/chat', { project: 'hello', message: 'make it red' });
  assert.equal(r.status, 202);
  assert.equal(typeof r.body.runId, 'string');
  const delta = await ev.waitFor((e) => e.type === 'chat.delta' && e.runId === r.body.runId);
  assert.equal(delta.text, 'you said: make it red');
  assert.equal(typeof delta.ts, 'number');
  const b = await s.api('POST', '/api/chat', { project: 'hello', message: 'again' });
  assert.equal(b.status, 409);
  assert.equal(b.body.code, 'BUSY');
  const st = await s.api('POST', '/api/chat/stop', { runId: r.body.runId });
  assert.deepEqual(st.body, { ok: true });
  const done = await ev.waitFor((e) => e.type === 'chat.done' && e.runId === r.body.runId);
  assert.equal(done.stopped, true);
  assert.equal((await s.api('POST', '/api/chat/stop', { runId: 'nope' })).status, 404);
});

test('validation and sessions', async () => {
  assert.equal((await s.api('POST', '/api/chat', { project: 'nope', message: 'x' })).status, 404);
  assert.equal((await s.api('POST', '/api/chat', { project: 'hello' })).status, 400);
  const r = await s.api('GET', '/api/chat/sessions?project=hello');
  assert.deepEqual(r.body, [{ sessionId: 's1', started: 1, updated: 2, lastMessage: 'hi' }]);
});

test('POST /api/projects writes CLAUDE.md through the chat module', async () => {
  const r = await s.api('POST', '/api/projects', { name: 'withchat' });
  assert.equal(r.status, 201);
  assert.match(fs.readFileSync(path.join(s.projects, 'withchat/CLAUDE.md'), 'utf8'), /# withchat \(fake chat/);
});
