// Console panel: tabs for build output, emulator log, serial monitor, board (flash/SD) and problems.
import { h } from './dom.js';
import { parseDiagnosticLine } from '../lib/diagnostics.js';

const MAX_LINES = 4000;
const CHANNELS = [
  { id: 'build', label: 'Build' },
  { id: 'emu', label: 'Emulator' },
  { id: 'serial', label: 'Serial' },
  { id: 'board', label: 'Board' },
  { id: 'problems', label: 'Problems' },
];

export function createConsole(el, { onLocation, serial }) {
  const chans = Object.fromEntries(CHANNELS.map((c) => [c.id, { ...c, lines: [], partial: '', unread: false }]));
  let current = 'build';
  let filter = '';
  let problems = [];

  const tabEls = {};
  const tabsRow = h('div', { class: 'console-tabs' });
  for (const c of CHANNELS) {
    tabEls[c.id] = h('div', { class: 'ctab', 'data-ch': c.id, onclick: () => show(c.id) });
    tabsRow.append(tabEls[c.id]);
  }
  const filterIn = h('input', { type: 'text', placeholder: 'Filter', 'aria-label': 'Filter console',
    oninput: () => { filter = filterIn.value.toLowerCase(); renderBody(); } });
  const stampToggle = h('input', { type: 'checkbox', onchange: () => renderBody() });
  tabsRow.append(h('div', { class: 'console-tools' }, filterIn,
    h('label', { class: 'toggle small', title: 'Show timestamps' }, stampToggle, 'Time'),
    h('button', { class: 'small', title: 'Clear this tab', onclick: () => clear(current) }, 'Clear')));
  const body = h('div', { class: 'console-body', role: 'log' });

  // Serial bar
  const portSel = h('select', { class: 'small', 'aria-label': 'Serial port', onchange: () => serial.portChanged?.(portSel.value) });
  const baudSel = h('select', { class: 'small', 'aria-label': 'Baud' },
    ...[115200, 230400, 460800, 921600, 9600, 57600].map((b) => h('option', { value: b }, String(b))));
  const openBtn = h('button', { class: 'small', onclick: () => serial.open(portSel.value, +baudSel.value) }, 'Open monitor');
  const closeBtn = h('button', { class: 'small', onclick: () => serial.close(portSel.value) }, 'Close');
  const sendIn = h('input', { type: 'text', placeholder: 'Send to serial (Enter)', 'aria-label': 'Serial input',
    onkeydown: (e) => { if (e.key === 'Enter' && sendIn.value) { serial.write(portSel.value, sendIn.value + '\n'); sendIn.value = ''; } } });
  const serialBar = h('div', { class: 'serial-bar', hidden: true },
    h('span', { class: 'muted' }, 'Port'), portSel,
    h('button', { class: 'small icon', title: 'Refresh ports', onclick: () => serial.refreshPorts() }, '↻'),
    baudSel, openBtn, closeBtn, sendIn);

  el.replaceChildren(tabsRow, body, serialBar);

  const atBottom = () => body.scrollHeight - body.scrollTop - body.clientHeight < 30;
  const fmtTs = (ts) => { const d = new Date(ts); return d.toTimeString().slice(0, 8) + '.' + String(d.getMilliseconds()).padStart(3, '0'); };

  function lineEl(l) {
    const row = h('div', { class: `ln ${l.cls || ''}` });
    if (stampToggle.checked) row.append(h('span', { class: 'ts' }, fmtTs(l.ts)));
    const d = l.diag;
    if (d && onLocation) {
      const m = l.text.indexOf(`:${d.line}:`);
      const pre = m > 0 ? l.text.slice(0, m + String(d.line).length + 2 + (d.col ? String(d.col).length + 1 : 0)) : '';
      if (pre && l.text.startsWith(pre)) {
        row.append(h('a', { class: 'loc', onclick: () => onLocation(d) }, pre), l.text.slice(pre.length));
        return row;
      }
    }
    row.append(l.text);
    return row;
  }

  function renderTabs() {
    for (const c of CHANNELS) {
      const ch = chans[c.id];
      const t = tabEls[c.id];
      t.className = `ctab${c.id === current ? ' active' : ''}`;
      t.replaceChildren(c.label);
      if (c.id === 'problems' && problems.length) {
        const errs = problems.filter((p) => p.severity === 'error').length;
        t.append(h('span', { class: `count${errs ? ' err' : ''}` }, String(problems.length)));
      } else if (ch.unread && c.id !== current) t.append(h('span', { class: 'unread' }));
    }
    serialBar.hidden = current !== 'serial';
  }

  function renderBody() {
    body.replaceChildren();
    if (current === 'problems') {
      if (!problems.length) body.append(h('div', { class: 'ln sys' }, 'No problems.'));
      for (const p of problems) {
        if (filter && !`${p.file} ${p.message}`.toLowerCase().includes(filter)) continue;
        body.append(h('div', { class: 'problem', onclick: () => onLocation?.(p) },
          h('span', { class: `sev ln ${p.severity === 'error' ? 'err' : p.severity === 'warning' ? 'warn' : 'sys'}` }, p.severity),
          h('span', { class: 'where' }, `${p.file}:${p.line}${p.col ? ':' + p.col : ''}`),
          h('span', {}, p.message)));
      }
      return;
    }
    const ch = chans[current];
    const frag = document.createDocumentFragment();
    for (const l of ch.lines) if (!filter || l.text.toLowerCase().includes(filter)) frag.append(lineEl(l));
    if (ch.partial) frag.append(lineEl({ text: ch.partial, ts: Date.now(), cls: 'partial' }));
    body.append(frag);
    body.scrollTop = body.scrollHeight;
  }

  function push(chId, text, cls = '') {
    const ch = chans[chId];
    const stick = chId === current && atBottom();
    const lines = String(text).split('\n');
    const added = [];
    for (const t of lines) {
      const diag = chId === 'build' ? parseDiagnosticLine(t) : null;
      const c = cls || (diag ? (diag.severity === 'error' ? 'err' : diag.severity === 'warning' ? 'warn' : '') : '');
      const l = { text: t, cls: c, ts: Date.now(), diag };
      ch.lines.push(l);
      added.push(l);
    }
    if (ch.lines.length > MAX_LINES) ch.lines.splice(0, ch.lines.length - MAX_LINES);
    if (chId === current) {
      if (body.childElementCount > MAX_LINES + 200) renderBody();
      else {
        body.querySelector('.ln.partial')?.remove();
        for (const l of added) if (!filter || l.text.toLowerCase().includes(filter)) body.append(lineEl(l));
        if (ch.partial) body.append(lineEl({ text: ch.partial, ts: Date.now(), cls: 'partial' }));
      }
      if (stick) body.scrollTop = body.scrollHeight;
    } else if (!ch.unread) { ch.unread = true; renderTabs(); }
  }

  /** Raw stream text that may contain partial lines (serial). */
  function pushRaw(chId, text) {
    const ch = chans[chId];
    const all = ch.partial + String(text).replace(/\r\n?/g, '\n');
    const parts = all.split('\n');
    ch.partial = parts.pop();
    if (parts.length) push(chId, parts.join('\n'));
    else if (chId === current) {
      const stick = atBottom();
      body.querySelector('.ln.partial')?.remove();
      if (ch.partial) body.append(lineEl({ text: ch.partial, ts: Date.now(), cls: 'partial' }));
      if (stick) body.scrollTop = body.scrollHeight;
    }
  }

  function clear(chId) {
    if (chId === 'problems') return;
    chans[chId].lines = []; chans[chId].partial = '';
    if (chId === current) renderBody();
  }

  function show(chId) {
    current = chId;
    chans[chId].unread = false;
    renderTabs();
    renderBody();
  }

  renderTabs();
  renderBody();
  return {
    log: push, raw: pushRaw, clear, show,
    get current() { return current; },
    setProblems(list) { problems = list || []; renderTabs(); if (current === 'problems') renderBody(); },
    setPorts(ports, selected) {
      const prev = selected || portSel.value;
      portSel.replaceChildren(...(ports.length ? ports : [{ path: '', likely: false }]).map((p) =>
        h('option', { value: p.path }, p.path ? `${p.path}${p.likely ? ' ★' : ''}` : '(no ports)')));
      if (ports.some((p) => p.path === prev)) portSel.value = prev;
      else { const likely = ports.find((p) => p.likely); if (likely) portSel.value = likely.path; }
    },
    get port() { return portSel.value || undefined; },
    setBaud(b) { if ([...baudSel.options].some((o) => +o.value === b)) baudSel.value = String(b); },
    setSerialOpen(open) { openBtn.disabled = !!open; closeBtn.disabled = !open; },
  };
}
