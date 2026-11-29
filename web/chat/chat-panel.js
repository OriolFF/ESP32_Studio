// esp32_dev chat panel. Contract: server/API.md, "Chat panel".
//
//   import { mountChatPanel } from '/chat/chat-panel.js';
//   const panel = mountChatPanel(el, { getProject, api, events });
//   panel.destroy();
//
// Renders a Claude chat for the current project: streamed assistant text, collapsible tool
// rows, a diff summary when a run ends, Stop, and session continuity per project (the
// session id is kept in localStorage; "New chat" starts a fresh session). The IDE refreshes
// editor buffers itself on file.changed; this panel only renders.
// Clicking a changed file in a diff summary dispatches a bubbling `e32-open-file` CustomEvent
// ({detail: {project, path}}) on the panel element, which the IDE may handle.

const LS_PREFIX = 'e32.chat.session.';

function lsGet(key) {
  try { return localStorage.getItem(key); } catch { return null; }
}
function lsSet(key, value) {
  try { localStorage.setItem(key, value); } catch { /* storage unavailable */ }
}

function h(tag, attrs = {}, ...children) {
  const el = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs)) {
    if (v == null || v === false) continue;
    if (k === 'class') el.className = v;
    else if (k === 'text') el.textContent = v;
    else if (k.startsWith('on')) el.addEventListener(k.slice(2), v);
    else el.setAttribute(k, v === true ? '' : v);
  }
  for (const c of children.flat()) if (c != null) el.append(c);
  return el;
}

// Minimal, safe markdown: ``` fences, `inline code`, **bold**, paragraphs and line breaks.
function renderMarkdown(target, text) {
  target.textContent = '';
  const parts = text.replace(/^\s+/, '').split(/```/);
  parts.forEach((part, i) => {
    if (i % 2 === 1) {
      const nl = part.indexOf('\n');
      const body = nl >= 0 && /^[\w+#.-]*$/.test(part.slice(0, nl).trim()) ? part.slice(nl + 1) : part;
      target.append(h('pre', { class: 'e32-chat-code' }, h('code', { text: body.replace(/\n$/, '') })));
      return;
    }
    for (const para of part.split(/\n{2,}/)) {
      if (!para.trim()) continue;
      const p = h('p');
      const tokens = para.split(/(`[^`\n]+`|\*\*[^*\n]+\*\*)/);
      for (const t of tokens) {
        if (!t) continue;
        if (t.startsWith('`') && t.endsWith('`') && t.length > 2) p.append(h('code', { text: t.slice(1, -1) }));
        else if (t.startsWith('**') && t.endsWith('**') && t.length > 4) p.append(h('strong', { text: t.slice(2, -2) }));
        else {
          const lines = t.split('\n');
          lines.forEach((line, j) => { if (j) p.append(h('br')); p.append(line); });
        }
      }
      target.append(p);
    }
  });
}

function toolLabel(name, input) {
  const i = input || {};
  const base = (p) => String(p).split('/').pop();
  if (i.file_path) return base(i.file_path);
  if (i.command) return String(i.command).slice(0, 80);
  if (i.pattern) return String(i.pattern).slice(0, 80);
  if (i.path) return base(i.path);
  return '';
}

function shortId(id) { return id ? String(id).slice(0, 8) : ''; }

export function mountChatPanel(element, { getProject, api, events } = {}) {
  if (!element) throw new TypeError('mountChatPanel: element is required');
  if (typeof getProject !== 'function' || typeof api !== 'function' || !events || typeof events.on !== 'function') {
    throw new TypeError('mountChatPanel: { getProject, api, events } are required');
  }

  // ---- DOM ----
  const sessionLabel = h('span', { class: 'e32-chat-session', title: '' });
  const newBtn = h('button', { class: 'e32-chat-btn e32-chat-new', type: 'button', title: 'Start a new chat session', text: 'New chat' });
  const list = h('div', { class: 'e32-chat-list', role: 'log', 'aria-live': 'polite' });
  const input = h('textarea', {
    class: 'e32-chat-input', rows: '3', placeholder: 'Ask Claude to change this app…  (Enter to send, Shift+Enter for a new line)',
    'aria-label': 'Message to Claude',
  });
  const sendBtn = h('button', { class: 'e32-chat-btn e32-chat-send', type: 'button', text: 'Send' });
  const stopBtn = h('button', { class: 'e32-chat-btn e32-chat-stop', type: 'button', text: 'Stop', hidden: true });
  const root = h('div', { class: 'e32-chat' },
    h('div', { class: 'e32-chat-header' }, h('span', { class: 'e32-chat-title', text: 'Claude' }), sessionLabel, newBtn),
    list,
    h('div', { class: 'e32-chat-compose' }, input, h('div', { class: 'e32-chat-actions' }, stopBtn, sendBtn)),
  );
  element.append(root);

  // ---- state ----
  // Per project: { sessionId, view (div of messages), running: {runId|null, pendingMessage, stopRequested} }
  const projects = new Map();
  const runs = new Map(); // runId -> run view state
  const finished = new Set(); // runIds whose chat.done arrived
  let current = null;
  let destroyed = false;

  function proj(name) {
    let p = projects.get(name);
    if (!p) {
      const stored = lsGet(LS_PREFIX + name);
      p = {
        name,
        sessionId: stored || null,
        sessionKnown: stored !== null, // '' = the user chose "new chat"
        view: h('div', { class: 'e32-chat-view' }),
        activeRunId: null,
        sending: false,
        stopRequested: false,
      };
      projects.set(name, p);
      if (!p.sessionKnown) loadLatestSession(p);
    }
    return p;
  }

  async function loadLatestSession(p) {
    try {
      const list = await api('GET', `/api/chat/sessions?project=${encodeURIComponent(p.name)}`);
      if (!p.sessionKnown && Array.isArray(list) && list.length && list[0].sessionId) {
        p.sessionId = list[0].sessionId;
        p.sessionKnown = true;
        if (list[0].lastMessage) note(p, `Continuing the last session. Last message: “${String(list[0].lastMessage).slice(0, 120)}”`);
        render();
      }
    } catch { /* server without chat sessions: start fresh */ }
  }

  function setSession(p, id) {
    p.sessionId = id || null;
    p.sessionKnown = true;
    lsSet(LS_PREFIX + p.name, id || '');
  }

  function scrollDown() {
    const nearBottom = list.scrollHeight - list.scrollTop - list.clientHeight < 80;
    if (nearBottom || list.dataset.stick !== '0') list.scrollTop = list.scrollHeight;
  }
  list.addEventListener('scroll', () => {
    list.dataset.stick = list.scrollHeight - list.scrollTop - list.clientHeight < 80 ? '1' : '0';
  });

  function append(p, el) {
    p.view.append(el);
    if (p === current) scrollDown();
    return el;
  }
  function note(p, text, cls = '') {
    return append(p, h('div', { class: `e32-chat-note ${cls}`.trim(), text }));
  }
  function errorRow(p, text) {
    return append(p, h('div', { class: 'e32-chat-error', role: 'alert', text }));
  }
  function userBubble(p, text) {
    return append(p, h('div', { class: 'e32-chat-msg e32-chat-user' }, h('div', { class: 'e32-chat-text', text })));
  }

  function render() {
    if (destroyed) return;
    const name = getProject() || null;
    const p = name ? proj(name) : null;
    if (p !== current) {
      current = p;
      list.textContent = '';
      if (p) list.append(p.view);
      else list.append(h('div', { class: 'e32-chat-note', text: 'Open a project to chat with Claude.' }));
      list.dataset.stick = '1';
      scrollDown();
    }
    const busy = !!(p && (p.activeRunId || p.sending));
    sendBtn.hidden = busy;
    stopBtn.hidden = !busy;
    stopBtn.disabled = !!(p && p.stopRequested);
    sendBtn.disabled = !p;
    input.disabled = !p;
    newBtn.disabled = !p || busy;
    if (p && p.sessionId) {
      sessionLabel.textContent = `session ${shortId(p.sessionId)}`;
      sessionLabel.title = p.sessionId;
    } else {
      sessionLabel.textContent = p ? 'new session' : '';
      sessionLabel.title = '';
    }
    root.classList.toggle('e32-chat-busy', busy);
  }

  // ---- run views ----
  function runView(runId, p) {
    let r = runs.get(runId);
    if (r) return r;
    const body = h('div', { class: 'e32-chat-body' });
    const status = h('div', { class: 'e32-chat-status', text: 'Claude is working…' });
    const bubble = append(p, h('div', { class: 'e32-chat-msg e32-chat-assistant' }, body, status));
    r = { runId, project: p, bubble, body, status, textEl: null, text: '', tools: new Map() };
    runs.set(runId, r);
    return r;
  }

  function onStart(ev) {
    if (!ev.project) return;
    const p = proj(ev.project);
    if (!p.sending && !p.activeRunId && ev.message) userBubble(p, ev.message); // run started elsewhere (other tab)
    p.activeRunId = ev.runId;
    runView(ev.runId, p);
    if (p.stopRequested) requestStop(p);
    render();
  }

  function onDelta(ev) {
    const r = runs.get(ev.runId);
    if (!r || !ev.text) return;
    if (!r.textEl) {
      r.textEl = h('div', { class: 'e32-chat-text' });
      r.text = '';
      r.body.append(r.textEl);
    }
    r.text += ev.text;
    renderMarkdown(r.textEl, r.text);
    if (r.project === current) scrollDown();
  }

  function onTool(ev) {
    const r = runs.get(ev.runId);
    if (!r) return;
    r.textEl = null; // text after the tool goes into a new block
    const state = h('span', { class: 'e32-chat-tool-state', text: '…' });
    const label = toolLabel(ev.name, ev.input);
    let inputText;
    try { inputText = JSON.stringify(ev.input, null, 2); } catch { inputText = String(ev.input); }
    const result = h('pre', { class: 'e32-chat-tool-result', hidden: true });
    const row = h('details', { class: 'e32-chat-tool e32-chat-tool-running' },
      h('summary', {},
        h('span', { class: 'e32-chat-tool-name', text: ev.name || 'tool' }),
        label ? h('span', { class: 'e32-chat-tool-arg', text: label }) : null,
        state),
      h('pre', { class: 'e32-chat-tool-input', text: inputText }),
      result);
    r.body.append(row);
    r.tools.set(ev.toolUseId, { row, state, result });
    if (r.project === current) scrollDown();
  }

  function onToolResult(ev) {
    const r = runs.get(ev.runId);
    const t = r && r.tools.get(ev.toolUseId);
    if (!t) return;
    t.row.classList.remove('e32-chat-tool-running');
    t.row.classList.add(ev.ok ? 'e32-chat-tool-ok' : 'e32-chat-tool-fail');
    t.state.textContent = ev.ok ? 'done' : 'failed';
    if (ev.summary) { t.result.textContent = ev.summary; t.result.hidden = false; }
  }

  function diffSummary(p, files) {
    const total = files.reduce((a, f) => ({ added: a.added + (f.added || 0), removed: a.removed + (f.removed || 0) }), { added: 0, removed: 0 });
    const head = h('div', { class: 'e32-chat-diff-head' },
      `${files.length} file${files.length === 1 ? '' : 's'} changed `,
      h('span', { class: 'e32-chat-add', text: `+${total.added}` }), ' ',
      h('span', { class: 'e32-chat-del', text: `−${total.removed}` }));
    const ul = h('ul', { class: 'e32-chat-diff-files' }, files.map((f) => h('li', {},
      h('button', {
        type: 'button', class: 'e32-chat-file', text: f.path, title: `Open ${f.path}`,
        onclick: () => element.dispatchEvent(new CustomEvent('e32-open-file', { bubbles: true, detail: { project: p.name, path: f.path } })),
      }),
      f.created ? h('span', { class: 'e32-chat-tag', text: 'new' }) : null,
      f.deleted ? h('span', { class: 'e32-chat-tag', text: 'deleted' }) : null,
      h('span', { class: 'e32-chat-add', text: `+${f.added || 0}` }),
      h('span', { class: 'e32-chat-del', text: `−${f.removed || 0}` }))));
    return h('div', { class: 'e32-chat-diff' }, head, ul);
  }

  function onDone(ev) {
    const r = runs.get(ev.runId);
    const p = r ? r.project : (ev.project ? proj(ev.project) : null);
    if (!p) return;
    if (p.activeRunId === ev.runId) p.activeRunId = null;
    p.stopRequested = false;
    if (ev.sessionId) setSession(p, ev.sessionId);
    if (r) {
      r.status.remove();
      r.bubble.classList.add(ev.ok ? 'e32-chat-ok' : 'e32-chat-failed');
      for (const t of r.tools.values()) {
        if (t.row.classList.contains('e32-chat-tool-running')) {
          t.row.classList.remove('e32-chat-tool-running');
          t.state.textContent = ev.stopped ? 'stopped' : 'no result';
        }
      }
      if (Array.isArray(ev.filesChanged) && ev.filesChanged.length) r.bubble.append(diffSummary(p, ev.filesChanged));
      const meta = [];
      if (ev.stopped) meta.push('Stopped.');
      if (typeof ev.costUsd === 'number') meta.push(`$${ev.costUsd.toFixed(3)}`);
      if (meta.length) r.bubble.append(h('div', { class: 'e32-chat-meta', text: meta.join('  ') }));
      if (ev.error) r.bubble.append(h('div', { class: 'e32-chat-error', role: 'alert', text: ev.error }));
      runs.delete(ev.runId);
    }
    finished.add(ev.runId);
    if (!r && ev.error) errorRow(p, ev.error);
    if (p === current) scrollDown();
    render();
  }

  const handlers = {
    'chat.start': onStart, 'chat.delta': onDelta, 'chat.tool': onTool,
    'chat.tool_result': onToolResult, 'chat.done': onDone,
  };
  const unsubs = Object.entries(handlers).map(([type, fn]) => events.on(type, (ev) => {
    if (destroyed) return;
    try { fn(ev); } catch (e) { console.error('[chat-panel]', e); }
  }));

  // ---- actions ----
  async function send() {
    render();
    const p = current;
    const message = input.value.trim();
    if (!p || !message || p.activeRunId || p.sending) return;
    input.value = '';
    userBubble(p, message);
    p.sending = true;
    p.stopRequested = false;
    render();
    const body = { project: p.name, message };
    if (p.sessionId) body.sessionId = p.sessionId;
    try {
      const res = await api('POST', '/api/chat', body);
      if (res && res.runId && !p.activeRunId && !runs.has(res.runId) && !finished.has(res.runId)) {
        // chat.start may arrive after the HTTP reply; make sure the run view exists.
        p.activeRunId = res.runId;
        runView(res.runId, p);
      }
      if (p.stopRequested) requestStop(p);
    } catch (e) {
      const msg = e && e.message ? e.message : String(e);
      errorRow(p, e && e.code === 'BUSY' ? `Claude is already working on ${p.name}. Wait for it or press Stop.` : `Could not start Claude: ${msg}`);
      if (!input.value) input.value = message;
    } finally {
      p.sending = false;
      render();
    }
  }

  async function requestStop(p) {
    p.stopRequested = true;
    render();
    if (!p.activeRunId) return; // sent when the run id is known
    try {
      await api('POST', '/api/chat/stop', { runId: p.activeRunId });
    } catch (e) {
      p.stopRequested = false;
      errorRow(p, `Could not stop: ${e && e.message ? e.message : e}`);
      render();
    }
  }

  function newChat() {
    const p = current;
    if (!p || p.activeRunId || p.sending) return;
    setSession(p, null);
    note(p, 'New chat. Claude starts without the earlier conversation.', 'e32-chat-divider');
    render();
  }

  sendBtn.addEventListener('click', send);
  stopBtn.addEventListener('click', () => { if (current) requestStop(current); });
  newBtn.addEventListener('click', newChat);
  input.addEventListener('keydown', (e) => {
    if (e.key === 'Enter' && !e.shiftKey && !e.isComposing && !e.altKey && !e.ctrlKey && !e.metaKey) {
      e.preventDefault();
      send();
    }
  });

  // The IDE has no "project changed" event in the contract; check cheaply.
  const timer = setInterval(() => { if (getProject() !== (current && current.name)) render(); }, 400);
  render();

  return {
    destroy() {
      if (destroyed) return;
      destroyed = true;
      clearInterval(timer);
      for (const u of unsubs) { try { if (typeof u === 'function') u(); } catch { /* ignore */ } }
      root.remove();
    },
  };
}
