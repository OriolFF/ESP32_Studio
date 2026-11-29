// Monaco editor with tabs, dirty tracking, save, external-change reload/conflicts and build markers.
import { h } from './dom.js';
import { showModal, toast } from './modal.js';
import { languageFor, encodePath, isTextFile } from '../lib/tree.js';
import { diagnosticsToMarkers, normPath } from '../lib/diagnostics.js';
import { parsePrototypes, parseConstants } from '../lib/e32-header.js';

const MARKER_OWNER = 'e32-build';

export function createEditorManager({ monaco, el, tabsEl, conflictEl, api, getProject, onSave, onRun, onDirtyChange, onActiveChange, onCursor }) {
  monaco.editor.defineTheme('e32-dark', {
    base: 'vs-dark', inherit: true, rules: [],
    colors: { 'editor.background': '#1e2127', 'editorGutter.background': '#1e2127', 'editor.lineHighlightBackground': '#262a31',
      'editorWidget.background': '#262a31', 'minimap.background': '#1e2127' },
  });
  el.replaceChildren();
  const editor = monaco.editor.create(el, {
    model: null, theme: 'e32-dark', automaticLayout: true, fontSize: 13, tabSize: 4, insertSpaces: true,
    minimap: { enabled: true, scale: 1, renderCharacters: false }, scrollBeyondLastLine: false,
    renderWhitespace: 'selection', fixedOverflowWidgets: true, smoothScrolling: true,
  });
  const empty = h('div', { class: 'empty-editor', style: 'position:absolute;inset:0;display:flex;align-items:center;justify-content:center' }, 'Open a file from the tree.');
  el.append(empty);

  const buffers = new Map(); // path -> {model, savedVersion, viewState, conflict, saving}
  let order = [];            // tab order
  let active = null;
  let diagsByFile = new Map();

  const isDirty = (b) => b.model.getAlternativeVersionId() !== b.savedVersion;
  const dirtyPaths = () => [...buffers].filter(([, b]) => isDirty(b)).map(([p]) => p);
  const uriFor = (path) => monaco.Uri.from({ scheme: 'e32', authority: getProject() || 'none', path: '/' + path });

  async function fetchText(path) {
    const res = await api.request('GET', `/api/projects/${encodeURIComponent(getProject())}/files/${encodePath(path)}`, null, { raw: true });
    return { text: await res.text(), etag: res.headers.get('etag') };
  }

  function applyMarkers(path) {
    const b = buffers.get(path);
    if (!b) return;
    const model = b.model;
    const diags = diagsByFile.get(normPath(path)) || [];
    monaco.editor.setModelMarkers(model, MARKER_OWNER, diagnosticsToMarkers(diags,
      { getLine: (n) => (n <= model.getLineCount() ? model.getLineContent(n) : ''), lineCount: model.getLineCount() }));
  }

  function renderTabs() {
    tabsEl.replaceChildren(...order.map((path) => {
      const b = buffers.get(path);
      const errs = (diagsByFile.get(normPath(path)) || []).some((d) => d.severity === 'error');
      return h('div', {
        class: `tab${path === active ? ' active' : ''}${isDirty(b) ? ' dirty' : ''}${errs ? ' errors' : ''}`,
        role: 'tab', title: path, 'data-path': path,
        onmousedown: (e) => { if (e.button === 1) { e.preventDefault(); close(path); } },
        onclick: () => activate(path),
      }, h('span', { class: 'tname' }, path.split('/').pop()),
      h('span', { class: 'close', title: 'Close', onclick: (e) => { e.stopPropagation(); close(path); } }, h('span', {}, '×')));
    }));
    tabsEl.querySelector('.tab.active')?.scrollIntoView({ block: 'nearest', inline: 'nearest' });
    onDirtyChange?.(dirtyPaths());
  }

  function renderConflict() {
    const b = active && buffers.get(active);
    if (!b || !b.conflict) { conflictEl.hidden = true; conflictEl.replaceChildren(); return; }
    const path = active;
    conflictEl.hidden = false;
    const msg = b.conflict.deleted ? `${path} was deleted on disk while you have unsaved changes.`
      : `${path} changed on disk (${b.conflict.source === 'disk' ? 'external edit / Claude' : 'another client'}) while you have unsaved changes.`;
    conflictEl.replaceChildren(h('span', {}, '⚠ ' + msg), h('span', { class: 'grow' }),
      b.conflict.deleted ? null : h('button', { class: 'small', onclick: () => reloadFromDisk(path, true) }, 'Load disk version'),
      h('button', { class: 'small', onclick: () => { b.conflict = null; renderConflict(); } }, 'Keep mine'));
  }

  function activate(path) {
    const b = buffers.get(path);
    if (!b) return;
    if (active && active !== path && buffers.has(active)) buffers.get(active).viewState = editor.saveViewState();
    active = path;
    editor.setModel(b.model);
    if (b.viewState) editor.restoreViewState(b.viewState);
    empty.hidden = true;
    editor.focus();
    renderTabs();
    renderConflict();
    onActiveChange?.(path);
  }

  async function open(path, { line, col } = {}) {
    path = normPath(path);
    if (!buffers.has(path)) {
      if (!isTextFile(path)) { toast(`${path} is a binary file; it can't be edited here.`); return false; }
      let text;
      try { ({ text } = await fetchText(path)); } catch (err) { toast(`Open ${path}: ${err.message}`, 'err'); return false; }
      if (buffers.has(path)) return open(path, { line, col }); // opened meanwhile
      const uri = uriFor(path);
      monaco.editor.getModel(uri)?.dispose();
      const model = monaco.editor.createModel(text, languageFor(path), uri);
      const b = { model, savedVersion: model.getAlternativeVersionId(), viewState: null, conflict: null };
      model.onDidChangeContent(() => renderTabs());
      buffers.set(path, b);
      order.push(path);
      applyMarkers(path);
    }
    activate(path);
    if (line) {
      editor.setPosition({ lineNumber: line, column: col || 1 });
      editor.revealLineInCenterIfOutsideViewport(line);
      editor.focus();
    }
    return true;
  }

  async function save(path = active) {
    const b = buffers.get(path);
    if (!b) return false;
    if (b.conflict && !b.conflict.deleted) {
      const { value } = await showModal({
        title: 'Overwrite disk changes?',
        body: `${path} changed on disk after you started editing. Saving replaces the disk version with yours.`,
        actions: [{ label: 'Cancel', value: false }, { label: 'Overwrite', value: true, kind: 'danger' }],
      });
      if (!value) return false;
    }
    const version = b.model.getAlternativeVersionId();
    const text = b.model.getValue();
    const t0 = performance.now();
    onSave?.(path, 'start', t0);
    try {
      await api('PUT', `/api/projects/${encodeURIComponent(getProject())}/files/${encodePath(path)}`, text);
    } catch (err) {
      toast(`Save ${path} failed: ${err.message}`, 'err', 6000);
      onSave?.(path, 'error');
      return false;
    }
    b.savedVersion = version;
    b.conflict = null;
    renderTabs();
    renderConflict();
    onSave?.(path, 'done', t0);
    return true;
  }

  async function saveAll() {
    for (const p of dirtyPaths()) await save(p);
  }

  async function reloadFromDisk(path, force = false) {
    const b = buffers.get(path);
    if (!b) return;
    let text;
    try { ({ text } = await fetchText(path)); } catch (err) { return; }
    if (text === b.model.getValue()) {
      b.savedVersion = b.model.getAlternativeVersionId();
      b.conflict = null;
    } else if (!isDirty(b) || force) {
      // Silent reload, keeping cursor and scroll (edit op keeps undo history too).
      const isActive = path === active;
      const vs = isActive ? editor.saveViewState() : null;
      b.model.pushEditOperations([], [{ range: b.model.getFullModelRange(), text }], () => null);
      b.model.pushStackElement();
      if (vs) editor.restoreViewState(vs);
      b.savedVersion = b.model.getAlternativeVersionId();
      b.conflict = null;
      applyMarkers(path);
    } else {
      return 'conflict';
    }
    renderTabs();
    renderConflict();
    return 'ok';
  }

  /** file.changed for the current project. */
  async function handleFileChanged(evt) {
    const path = normPath(evt.path);
    const b = buffers.get(path);
    if (!b) return;
    if (evt.deleted) {
      if (isDirty(b)) { b.conflict = { deleted: true, source: evt.source }; renderConflict(); }
      else { closeNow(path); toast(`${path} was deleted on disk`); }
      return;
    }
    const r = await reloadFromDisk(path);
    if (r === 'conflict') { b.conflict = { source: evt.source }; renderConflict(); }
  }

  function closeNow(path) {
    const b = buffers.get(path);
    if (!b) return;
    monaco.editor.setModelMarkers(b.model, MARKER_OWNER, []);
    buffers.delete(path);
    const i = order.indexOf(path);
    order.splice(i, 1);
    if (active === path) {
      active = null;
      const next = order[Math.min(i, order.length - 1)];
      if (next) activate(next);
      else { editor.setModel(null); empty.hidden = false; onActiveChange?.(null); renderConflict(); }
    }
    b.model.dispose();
    renderTabs();
  }

  async function close(path) {
    const b = buffers.get(path);
    if (!b) return true;
    if (isDirty(b)) {
      const { value } = await showModal({
        title: 'Unsaved changes', body: `Save changes to ${path} before closing?`,
        actions: [{ label: 'Cancel', value: 'cancel' }, { label: "Don't save", value: 'discard', kind: 'danger' }, { label: 'Save', value: 'save', kind: 'primary' }],
      });
      if (!value || value === 'cancel') return false;
      if (value === 'save' && !(await save(path))) return false;
    }
    closeNow(path);
    return true;
  }

  /** Close everything (project switch). Asks once if anything is dirty. */
  async function closeAll() {
    const dirty = dirtyPaths();
    if (dirty.length) {
      const { value } = await showModal({
        title: 'Unsaved changes', body: `Save ${dirty.length} modified file(s) before switching? (${dirty.join(', ')})`,
        actions: [{ label: 'Cancel', value: 'cancel' }, { label: "Don't save", value: 'discard', kind: 'danger' }, { label: 'Save all', value: 'save', kind: 'primary' }],
      });
      if (!value || value === 'cancel') return false;
      if (value === 'save') await saveAll();
    }
    for (const p of [...order]) closeNow(p);
    return true;
  }

  function setDiagnostics(map) {
    diagsByFile = map;
    for (const p of buffers.keys()) applyMarkers(p);
    renderTabs();
  }

  editor.addCommand(monaco.KeyMod.CtrlCmd | monaco.KeyCode.KeyS, () => save());
  editor.addCommand(monaco.KeyMod.CtrlCmd | monaco.KeyCode.Enter, () => onRun?.());
  editor.onDidChangeCursorPosition((e) => onCursor?.(e.position));
  window.addEventListener('beforeunload', (e) => { if (dirtyPaths().length) { e.preventDefault(); e.returnValue = ''; } });

  return {
    editor, open, save, saveAll, close, closeAll, handleFileChanged, setDiagnostics,
    get active() { return active; }, dirtyPaths, openPaths: () => [...order],
    layout: () => editor.layout(),
  };
}

/** Completion + hover for the e32.h API (best effort; header from /hal/include/e32.h). */
export async function registerE32LanguageHelp(monaco) {
  let src;
  try {
    const res = await fetch('/hal/include/e32.h');
    if (!res.ok) return;
    src = await res.text();
  } catch { return; }
  const protos = parsePrototypes(src);
  const consts = parseConstants(src);
  const byName = new Map(protos.map((p) => [p.name, p]));
  monaco.languages.registerCompletionItemProvider('cpp', {
    provideCompletionItems(model, position) {
      const word = model.getWordUntilPosition(position);
      const range = { startLineNumber: position.lineNumber, endLineNumber: position.lineNumber, startColumn: word.startColumn, endColumn: word.endColumn };
      return {
        suggestions: [
          ...protos.map((p) => ({
            label: p.name, kind: monaco.languages.CompletionItemKind.Function, detail: p.signature, documentation: p.doc,
            insertText: p.params === 'void' || !p.params ? `${p.name}()` : `${p.name}($0)`,
            insertTextRules: monaco.languages.CompletionItemInsertTextRule.InsertAsSnippet, range,
          })),
          ...consts.map((c) => ({ label: c, kind: monaco.languages.CompletionItemKind.Constant, insertText: c, range })),
          ...['app_init', 'app_frame'].map((n) => ({ label: n, kind: monaco.languages.CompletionItemKind.Function,
            detail: n === 'app_init' ? 'void app_init(void)' : 'void app_frame(uint32_t dt_ms)', insertText: n, range })),
        ],
      };
    },
  });
  monaco.languages.registerHoverProvider('cpp', {
    provideHover(model, position) {
      const w = model.getWordAtPosition(position);
      const p = w && byName.get(w.word);
      if (!p) return null;
      return { contents: [{ value: '```c\n' + p.signature + '\n```' }, { value: p.doc || '' }] };
    },
  });
}
