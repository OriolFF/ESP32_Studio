// node --test tests/chat/
import { test, before, after } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { execFileSync } from 'node:child_process';
import { createChat, claudeArgs, ALLOWED_TOOLS } from '../../server/chat/index.mjs';
import { lineDiff, diffSnapshots, snapshot } from '../../server/chat/snapshot.mjs';
import { createStreamMapper } from '../../server/chat/stream.mjs';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(HERE, '../..');
const FAKE = path.join(HERE, 'fake-claude.mjs');
const HELLO = path.join(ROOT, 'examples/hello/main.cpp');

let tmp;
before(() => {
  tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'e32-chat-test-'));
  fs.chmodSync(FAKE, 0o755);
});
after(() => { fs.rmSync(tmp, { recursive: true, force: true }); });

function makeProject(name) {
  const dir = path.join(tmp, name);
  fs.mkdirSync(dir, { recursive: true });
  // the fake claude edits E32_YELLOW -> E32_RED, so start from a yellow ball whatever the sample uses
  fs.writeFileSync(path.join(dir, 'main.cpp'), fs.readFileSync(HELLO, 'utf8').replace(/ball_color = E32_\w+/, 'ball_color = E32_YELLOW'));
  fs.writeFileSync(path.join(dir, 'e32.json'), JSON.stringify({ name, board: 'fnk0114s' }));
  return dir;
}

function harness(extra = {}) {
  const events = [];
  const waiters = [];
  const log = path.join(tmp, `log-${Math.random().toString(36).slice(2)}.jsonl`);
  const chat = createChat({
    root: ROOT,
    projectDir: (n) => path.join(tmp, n),
    emit: (e) => { events.push(e); for (const w of [...waiters]) w(e); },
    claudeBin: FAKE,
    env: { FAKE_CLAUDE_LOG: log },
    ...extra,
  });
  const waitDone = (runId, ms = 10000) => new Promise((resolve, reject) => {
    const hit = events.find((e) => e.type === 'chat.done' && e.runId === runId);
    if (hit) return resolve(hit);
    const t = setTimeout(() => reject(new Error('timeout waiting for chat.done')), ms);
    const w = (e) => {
      if (e.type === 'chat.done' && e.runId === runId) {
        clearTimeout(t); waiters.splice(waiters.indexOf(w), 1); resolve(e);
      }
    };
    waiters.push(w);
  });
  const calls = () => (fs.existsSync(log) ? fs.readFileSync(log, 'utf8').trim().split('\n').map(JSON.parse) : []);
  return { chat, events, waitDone, calls };
}

test('claudeArgs: stream-json, allowlist, resume', () => {
  const a = claudeArgs({});
  for (const f of ['-p', '--verbose', '--include-partial-messages']) assert.ok(a.includes(f), f);
  assert.equal(a[a.indexOf('--output-format') + 1], 'stream-json');
  assert.equal(a[a.indexOf('--permission-mode') + 1], 'dontAsk');
  assert.ok(!a.includes('--dangerously-skip-permissions'));
  assert.ok(!a.includes('--resume'));
  assert.ok(ALLOWED_TOOLS.includes('Bash(npm run build:wasm*)'));
  const b = claudeArgs({ sessionId: 'abc' });
  assert.equal(b[b.indexOf('--resume') + 1], 'abc');
});

test('run maps stream-json to chat events, edits the file, reports filesChanged', async () => {
  const dir = makeProject('p1');
  const { chat, events, waitDone, calls } = harness();
  const runId = chat.start({ project: 'p1', message: 'make the ball red' });
  assert.equal(typeof runId, 'string');
  const done = await waitDone(runId);
  const mine = events.filter((e) => e.runId === runId);
  const types = mine.map((e) => e.type);

  assert.equal(types[0], 'chat.start');
  assert.equal(mine[0].project, 'p1');
  assert.equal(mine[0].sessionId, undefined);
  assert.equal(types.at(-1), 'chat.done');
  assert.ok(types.indexOf('chat.tool') < types.indexOf('chat.tool_result'));

  const text = mine.filter((e) => e.type === 'chat.delta').map((e) => e.text).join('');
  assert.equal(text, 'I will make the ball red.\n\nDone.'); // no duplication from the assistant message

  const tool = mine.find((e) => e.type === 'chat.tool');
  assert.equal(tool.toolUseId, 'toolu_1');
  assert.equal(tool.name, 'Edit');
  assert.equal(tool.input.new_string, 'E32_RED');
  assert.equal(mine.filter((e) => e.type === 'chat.tool').length, 1);
  const tr = mine.find((e) => e.type === 'chat.tool_result');
  assert.deepEqual([tr.toolUseId, tr.ok], ['toolu_1', true]);
  assert.match(tr.summary, /has been updated/);

  assert.equal(done.ok, true);
  assert.equal(done.costUsd, 0.0123);
  assert.match(done.sessionId, /^[0-9a-f-]{36}$/);
  assert.deepEqual(done.filesChanged, [{ path: 'main.cpp', added: 2, removed: 1 }]);
  assert.match(fs.readFileSync(path.join(dir, 'main.cpp'), 'utf8'), /ball_color = E32_RED/);

  const [call] = calls();
  assert.equal(call.prompt, 'make the ball red');
  assert.equal(fs.realpathSync(call.cwd), fs.realpathSync(dir));
  assert.ok(!call.args.includes('--resume'));
});

test('follow-up resumes the same session and sessions are persisted per project', async () => {
  const dir = makeProject('p2');
  const { chat, waitDone, calls, events } = harness();
  const d1 = await waitDone(chat.start({ project: 'p2', message: 'first' }));
  const sid = d1.sessionId;
  const r2 = chat.start({ project: 'p2', message: 'second message', sessionId: sid });
  const d2 = await waitDone(r2);
  assert.equal(d2.sessionId, sid);
  assert.equal(events.find((e) => e.type === 'chat.start' && e.runId === r2).sessionId, sid);
  const c = calls();
  assert.equal(c.length, 2);
  assert.equal(c[1].args[c[1].args.indexOf('--resume') + 1], sid);

  const file = path.join(dir, '.e32', 'chat-sessions.json');
  assert.ok(fs.existsSync(file));
  // A new chat instance (server restart) still sees the session.
  const s = harness().chat.sessions('p2');
  assert.equal(s.length, 1);
  assert.equal(s[0].sessionId, sid);
  assert.equal(s[0].lastMessage, 'second message');
  assert.equal(typeof s[0].started, 'number');
  // .e32/ is hidden: not part of filesChanged.
  assert.ok(!d2.filesChanged.some((f) => f.path.startsWith('.e32')));
});

test('one run per project: BUSY; stop kills the process tree and emits stopped', async () => {
  makeProject('p3');
  makeProject('p3b');
  const { chat, waitDone, events } = harness();
  const runId = chat.start({ project: 'p3', message: 'SLEEP please' });
  assert.throws(() => chat.start({ project: 'p3', message: 'again' }), (e) => e.code === 'BUSY');
  // Another project is independent.
  const other = chat.start({ project: 'p3b', message: 'hi' });
  await waitDone(other);
  // Wait until the fake has printed its init line (so the session id is known).
  await new Promise((r) => setTimeout(r, 300));
  assert.equal(chat.stop(runId), true);
  const done = await waitDone(runId);
  assert.equal(done.stopped, true);
  assert.equal(done.ok, false);
  assert.ok(done.sessionId);
  assert.deepEqual(done.filesChanged, []);
  assert.equal(events.filter((e) => e.type === 'chat.done' && e.runId === runId).length, 1);
  assert.equal(chat.stop(runId), false);
  // The grandchild (SLEEP spawns one) must be gone too.
  await new Promise((r) => setTimeout(r, 300));
  const ps = execFileSync('ps', ['-axo', 'command']).toString();
  assert.ok(!ps.includes('setInterval(()=>{},1000)'), 'grandchild still running');
  // The project is free again.
  const r = chat.start({ project: 'p3', message: 'hi' });
  assert.equal((await waitDone(r)).ok, true);
});

test('errors: error result, crash without result, missing binary, bad input', async () => {
  makeProject('p4');
  const { chat, waitDone } = harness();
  const d1 = await waitDone(chat.start({ project: 'p4', message: 'FAIL' }));
  assert.equal(d1.ok, false);
  assert.match(d1.error, /overloaded/);
  const d2 = await waitDone(chat.start({ project: 'p4', message: 'CRASH' }));
  assert.equal(d2.ok, false);
  assert.match(d2.error, /code 3.*boom/s);

  const missing = harness({ claudeBin: path.join(tmp, 'no-such-claude') });
  const d3 = await missing.waitDone(missing.chat.start({ project: 'p4', message: 'hi' }));
  assert.equal(d3.ok, false);
  assert.equal(d3.code, 'TOOL_MISSING');

  assert.throws(() => chat.start({ project: 'p4', message: '  ' }), (e) => e.code === 'BAD_REQUEST');
  assert.throws(() => chat.start({ project: 'nope', message: 'x' }), (e) => e.code === 'NOT_FOUND');
  assert.throws(() => chat.start({ project: 'p4', message: 'x', sessionId: '../x' }), (e) => e.code === 'BAD_REQUEST');
});

test('close() stops every run', async () => {
  makeProject('p5');
  const { chat, waitDone } = harness();
  const runId = chat.start({ project: 'p5', message: 'SLEEP' });
  await new Promise((r) => setTimeout(r, 200));
  chat.close();
  assert.equal((await waitDone(runId)).stopped, true);
});

test('writeProjectClaudeMd renders the board limits and the API', () => {
  const dir = makeProject('p6');
  const { chat } = harness();
  chat.writeProjectClaudeMd('p6');
  const md = fs.readFileSync(path.join(dir, 'CLAUDE.md'), 'utf8');
  assert.doesNotMatch(md, /\{\{[A-Z_]+\}\}/);
  assert.match(md, /480x320/);
  assert.match(md, /60 KB/);
  assert.match(md, /PSRAM: \*\*none\*\*/);
  assert.match(md, /16384 bytes/);
  assert.match(md, /about \*\*31 ms\*\*/);
  assert.match(md, /npm run build:wasm/);
  assert.match(md, /No Arduino APIs/);
  assert.match(md, /e32_fill_circle/);
  assert.match(md, /Freenove FNK0114S/);
  assert.ok(md.includes(path.join(ROOT, 'hal/include/e32.h')), 'absolute e32.h path for a project outside the repo');
});

test('every e32.h function is mentioned in the CLAUDE.md template', () => {
  const h = fs.readFileSync(path.join(ROOT, 'hal/include/e32.h'), 'utf8');
  const tpl = fs.readFileSync(path.join(ROOT, 'server/chat/CLAUDE.template.md'), 'utf8');
  const fns = [...h.matchAll(/\b(e32_[a-z0-9_]+)\s*\(/g)].map((m) => m[1]);
  const missing = [...new Set(fns)].filter((f) => !tpl.includes(f));
  assert.deepEqual(missing, []);
});

test('lineDiff and diffSnapshots', () => {
  assert.deepEqual(lineDiff('a\nb\nc\n', 'a\nB\nc\n'), { added: 1, removed: 1 });
  assert.deepEqual(lineDiff('', 'x\ny\n'), { added: 2, removed: 0 });
  assert.deepEqual(lineDiff('a\nb\nc\nd\n', 'a\nc\nd\ne\n'), { added: 1, removed: 1 });
  const d = diffSnapshots(new Map([['a.cpp', 'x\n'], ['gone.h', '1\n2\n']]), new Map([['a.cpp', 'x\n'], ['new.c', 'q\n']]));
  assert.deepEqual(d, [
    { path: 'gone.h', added: 0, removed: 2, deleted: true },
    { path: 'new.c', added: 1, removed: 0, created: true },
  ]);
  const dir = makeProject('p7');
  fs.mkdirSync(path.join(dir, 'build'));
  fs.writeFileSync(path.join(dir, 'build', 'x.txt'), 'no');
  fs.writeFileSync(path.join(dir, 'blob.bin'), Buffer.from([1, 0, 2]));
  assert.deepEqual([...snapshot(dir).keys()].sort(), ['e32.json', 'main.cpp']);
});

test('stream mapper without partial messages uses assistant text; ignores sub-agents and junk', () => {
  const ev = [];
  const m = createStreamMapper('r', (e) => ev.push(e));
  m.push('not json\n');
  m.push(JSON.stringify({ type: 'system', subtype: 'init', session_id: 's1' }) + '\n');
  m.push(JSON.stringify({ type: 'assistant', parent_tool_use_id: 'x', message: { content: [{ type: 'text', text: 'sub' }] } }) + '\n');
  m.push(JSON.stringify({ type: 'assistant', message: { id: 'm', content: [{ type: 'text', text: 'Hel' }] } }));
  m.push('\n');
  m.push(JSON.stringify({ type: 'user', message: { content: [{ type: 'tool_result', tool_use_id: 't', is_error: true, content: [{ type: 'text', text: 'x'.repeat(900) }] }] } }) + '\n');
  m.end();
  assert.equal(m.state.sessionId, 's1');
  assert.deepEqual(ev[0], { type: 'chat.delta', runId: 'r', text: 'Hel' });
  assert.equal(ev[1].ok, false);
  assert.ok(ev[1].summary.length <= 501);
  assert.equal(ev.length, 2);
});
