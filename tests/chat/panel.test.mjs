// Exercises web/chat/chat-panel.js against a tiny DOM shim (no browser, no deps).
import { test } from 'node:test';
import assert from 'node:assert/strict';

class El {
  constructor(tag) {
    this.tagName = tag.toUpperCase(); this.children = []; this.parent = null; this.attrs = {};
    this.listeners = {}; this._text = ''; this.className = ''; this.dataset = {};
    this.hidden = false; this.disabled = false; this.value = '';
    this.scrollTop = 0; this.scrollHeight = 0; this.clientHeight = 0;
    const self = this;
    this.classList = {
      add: (c) => { if (!self.cls().includes(c)) self.className = [...self.cls(), c].join(' '); },
      remove: (c) => { self.className = self.cls().filter((x) => x !== c).join(' '); },
      contains: (c) => self.cls().includes(c),
      toggle: (c, on) => (on ? self.classList.add(c) : self.classList.remove(c)),
    };
  }
  cls() { return this.className.split(/\s+/).filter(Boolean); }
  setAttribute(k, v) { this.attrs[k] = v; if (k === 'hidden') this.hidden = true; }
  append(...cs) {
    for (const c of cs) {
      const n = typeof c === 'string' ? Object.assign(new El('#text'), { _text: c }) : c;
      if (n.parent) n.remove();
      n.parent = this; this.children.push(n);
    }
  }
  remove() { if (this.parent) { this.parent.children.splice(this.parent.children.indexOf(this), 1); this.parent = null; } }
  set textContent(t) { this.children = []; this._text = String(t); }
  get textContent() { return this._text + this.children.map((c) => c.textContent).join(''); }
  addEventListener(t, fn) { (this.listeners[t] ||= []).push(fn); }
  dispatchEvent(ev) {
    for (let n = this; n; n = ev.bubbles ? n.parent : null) for (const fn of n.listeners[ev.type] || []) fn(ev);
    return true;
  }
  fire(type, props = {}) { this.dispatchEvent({ type, preventDefault() {}, ...props }); }
  all(pred, out = []) { for (const c of this.children) { if (pred(c)) out.push(c); c.all(pred, out); } return out; }
  q(cls) { return this.all((n) => n.cls().includes(cls)); }
}
globalThis.document = { createElement: (t) => new El(t) };
globalThis.CustomEvent = class { constructor(type, o = {}) { this.type = type; this.bubbles = !!o.bubbles; this.detail = o.detail; } };
const store = new Map();
globalThis.localStorage = { getItem: (k) => (store.has(k) ? store.get(k) : null), setItem: (k, v) => store.set(k, String(v)) };

const { mountChatPanel } = await import('../../web/chat/chat-panel.js');
const tick = () => new Promise((r) => setTimeout(r, 0));

function setup({ sessions = [] } = {}) {
  const subs = {};
  const events = { on(t, fn) { (subs[t] ||= []).push(fn); return () => subs[t].splice(subs[t].indexOf(fn), 1); } };
  const fire = (e) => (subs[e.type] || []).forEach((f) => f(e));
  const calls = [];
  let n = 0;
  const api = async (method, path, body) => {
    calls.push({ method, path, body });
    if (path.startsWith('/api/chat/sessions')) return sessions;
    if (path === '/api/chat/stop') return { ok: true };
    if (body.message === 'busy') throw Object.assign(new Error('busy'), { code: 'BUSY' });
    const runId = `r${++n}`;
    fire({ type: 'chat.start', runId, project: 'hello', message: body.message, sessionId: body.sessionId });
    return { runId };
  };
  const el = new El('div');
  const panel = mountChatPanel(el, { getProject: () => 'hello', api, events });
  const input = el.q('e32-chat-input')[0];
  const send = async (text) => { input.value = text; input.fire('keydown', { key: 'Enter' }); await tick(); };
  return { el, panel, fire, calls, input, send, subs };
}

test('streams a run: text, tool row, diff summary, session kept for the follow-up', async () => {
  store.clear();
  const { el, panel, fire, calls, send, input, subs } = setup();
  await tick();
  await send('make the ball red');
  assert.equal(calls.at(-1).path, '/api/chat');
  assert.equal(calls.at(-1).body.sessionId, undefined);
  assert.equal(input.value, '');
  assert.equal(el.q('e32-chat-user')[0].textContent, 'make the ball red');
  assert.equal(el.q('e32-chat-user').length, 1); // chat.start did not duplicate it
  assert.equal(el.q('e32-chat-stop')[0].hidden, false);
  assert.equal(el.q('e32-chat-send')[0].hidden, true);

  fire({ type: 'chat.delta', runId: 'r1', text: 'Making it ' });
  fire({ type: 'chat.delta', runId: 'r1', text: '**red**.' });
  fire({ type: 'chat.tool', runId: 'r1', toolUseId: 't1', name: 'Edit', input: { file_path: '/a/b/main.cpp' } });
  fire({ type: 'chat.tool_result', runId: 'r1', toolUseId: 't1', ok: true, summary: 'updated' });
  fire({ type: 'chat.delta', runId: 'r1', text: '\n\nDone `vx`.' });
  fire({ type: 'chat.done', runId: 'r1', sessionId: 'sess-abc', ok: true, costUsd: 0.1, filesChanged: [{ path: 'main.cpp', added: 2, removed: 1 }] });

  const texts = el.q('e32-chat-text').filter((t) => !t.parent.cls().includes('e32-chat-user'));
  assert.deepEqual(texts.map((t) => t.textContent), ['Making it red.', 'Done vx.']);
  const tool = el.q('e32-chat-tool')[0];
  assert.ok(tool.cls().includes('e32-chat-tool-ok'));
  assert.match(tool.textContent, /Edit.*main\.cpp.*done/);
  assert.match(el.q('e32-chat-diff')[0].textContent, /1 file changed \+2 −1/);
  assert.equal(el.q('e32-chat-status').length, 0);
  assert.equal(el.q('e32-chat-send')[0].hidden, false);
  assert.match(el.q('e32-chat-session')[0].textContent, /sess-abc/);
  assert.equal(store.get('e32.chat.session.hello'), 'sess-abc');

  let opened = null;
  el.addEventListener('e32-open-file', (e) => { opened = e.detail; });
  el.q('e32-chat-file')[0].fire('click');
  assert.deepEqual(opened, { project: 'hello', path: 'main.cpp' });

  await send('and faster');
  assert.equal(calls.at(-1).body.sessionId, 'sess-abc');

  // Stop while running.
  el.q('e32-chat-stop')[0].fire('click');
  await tick();
  assert.deepEqual(calls.at(-1), { method: 'POST', path: '/api/chat/stop', body: { runId: 'r2' } });
  fire({ type: 'chat.done', runId: 'r2', sessionId: 'sess-abc', ok: false, stopped: true, filesChanged: [] });
  assert.match(el.q('e32-chat-meta').at(-1).textContent, /Stopped/);

  // New chat clears the session.
  el.q('e32-chat-new')[0].fire('click');
  assert.equal(store.get('e32.chat.session.hello'), '');
  await send('fresh');
  assert.equal(calls.at(-1).body.sessionId, undefined);
  fire({ type: 'chat.done', runId: 'r3', sessionId: 'sess-new', ok: false, error: 'API error', filesChanged: [] });
  assert.match(el.q('e32-chat-error').at(-1).textContent, /API error/);

  // Shift+Enter does not send.
  const before = calls.length;
  input.value = 'x'; input.fire('keydown', { key: 'Enter', shiftKey: true }); await tick();
  assert.equal(calls.length, before);

  panel.destroy();
  assert.equal(el.children.length, 0);
  assert.equal(Object.values(subs).flat().length, 0);
});

test('BUSY shows an inline error and keeps the message; resumes the latest server session', async () => {
  store.clear();
  const { el, send, input, calls, panel } = setup({ sessions: [{ sessionId: 'old-1', started: 1, lastMessage: 'hi' }] });
  await tick(); await tick();
  assert.match(el.q('e32-chat-session')[0].textContent, /old-1/);
  await send('busy');
  assert.match(el.q('e32-chat-error')[0].textContent, /already working/);
  assert.equal(input.value, 'busy');
  assert.equal(calls.at(-1).body.sessionId, 'old-1');
  panel.destroy();
});
