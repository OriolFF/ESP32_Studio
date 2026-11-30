// esp32_dev IDE: wires the server API (server/API.md), the /events stream, Monaco, the
// emulator runtime and the chat panel together. Plain ES module; no bundler.
import { createApi } from './lib/api.js';
import { createEventBus, connectEvents } from './lib/events.js';
import { groupByFile, summarize, normPath } from './lib/diagnostics.js';
import { shouldLoadBuild, createSaveTimer } from './lib/builds.js';
import { isSourceFile, encodePath, isTextFile } from './lib/tree.js';
import { h, $, store, fmtMs, fmtBytes } from './ui/dom.js';
import { showModal, confirmModal, toast, modalOpen } from './ui/modal.js';
import { initSplitters } from './ui/splitters.js';
import { createFileTree } from './ui/filetree.js';
import { createConsole } from './ui/console.js';
import { createEmulatorPanel } from './ui/emulator.js';
import { loadMonaco } from './ui/monaco.js';
import { createEditorManager, registerE32LanguageHelp } from './ui/editor.js';
import { openDevicesDialog } from './ui/devices.js';

const api = createApi();
const bus = createEventBus();
const events = { on: (type, fn) => bus.on(type, fn) };

const state = {
  settings: { autoBuild: true, debounceMs: 150, board: null },
  boards: [],
  profiles: new Map(),    // board id -> full profile
  projects: [],
  project: null,          // {name, root, board, files}
  board: null,            // selected board id
  loadedBuildId: null,    // last wasm build shown in the emulator
  handledBuilds: new Set(),
  myBuilds: new Map(),    // buildId -> project (from build.start)
  wasmBuilding: false,
  pendingRun: false,
  lastLatency: null,
  serialOpen: new Set(),
  ports: [],             // last /api/ports answer
};
const saveTimer = createSaveTimer();
const projectName = () => state.project?.name || '';
const enc = encodeURIComponent;

// ---------------------------------------------------------------- panels
const con = createConsole($('#console'), {
  onLocation: (d) => gotoLocation(d),
  serial: {
    open: (port, baud) => serialOpen(port, baud),
    close: (port) => serialClose(port),
    write: (port, data) => api('POST', '/api/serial/write', { port: port || undefined, data }).catch((e) => toast(e.message, 'err')),
    refreshPorts: () => refreshPorts(),
    portChanged: (port) => { if (port) store('port', port); updateDeviceLabel(); },
  },
});
con.setSerialOpen(false);

const tree = createFileTree($('#file-tree'), { onOpen: (path) => editorMgr?.open(path) });

const emu = createEmulatorPanel({
  container: $('#emu-container'), hint: $('#emu-focus-hint'), messageEl: $('#emu-message'), statsEl: $('#emu-stats'),
  onLog: (line) => con.log('emu', line, /^\[e32\]/.test(line) ? (/warn|over|error|trap/i.test(line) ? 'warn' : 'sys') : ''),
  onError: (err) => { con.log('emu', `[e32] error: ${err?.message || err}`, 'err'); setStatus('#st-emu', 'emulator error', 'fail'); },
  onStats: (s) => { $('#st-emu').textContent = s?.fps != null ? `${Math.round(s.fps)} fps` : ''; },
});

let editorMgr = null;
initSplitters({ onResize: () => { editorMgr?.layout(); emu.refit(); } });
window.addEventListener('resize', () => emu.refit());

function setStatus(sel, text, cls = '') {
  const el = $(sel);
  el.textContent = text;
  el.className = el.className.split(' ').filter((c) => c === 'conn').concat(cls ? [cls] : []).join(' ');
}

// ---------------------------------------------------------------- events
connectEvents({
  url: `${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/events`,
  bus,
  onStatus: (s) => setStatus('#st-conn', `● ${s === 'open' ? 'live' : s}`, s),
});

bus.on('hello', (e) => { if (e.settings) applySettings(e.settings); });
bus.on('ws.open', () => {
  // After a reconnect, resync anything we may have missed.
  if (!state.project) return;
  refreshFiles();
  for (const p of editorMgr?.openPaths() || []) editorMgr.handleFileChanged({ project: projectName(), path: p, source: 'disk' });
});

bus.on('file.changed', (e) => {
  if (e.project !== projectName()) return;
  editorMgr?.handleFileChanged(e);
  const known = tree.files.some((f) => f.path === normPath(e.path));
  if (e.deleted || !known) refreshFilesSoon();
});

bus.on('build.start', (e) => {
  state.myBuilds.set(String(e.buildId), e.project);
  if (state.myBuilds.size > 200) state.myBuilds.delete(state.myBuilds.keys().next().value);
  if (e.project !== projectName()) return;
  if (e.target === 'wasm') { state.wasmBuilding = true; setStatus('#st-build', `building #${e.buildId}${e.reason === 'auto' ? ' (auto)' : ''}…`, 'running'); }
  con.log('build', `── build #${e.buildId} ${e.target} for ${e.board} (${e.reason}) ──`, 'sys');
});
bus.on('build.log', (e) => {
  const p = state.myBuilds.get(String(e.buildId));
  if (p && p !== projectName()) return;
  con.log('build', e.line, e.stream === 'stderr' ? 'stderr' : '');
});
bus.on('build.done', (e) => handleBuildDone(e));

for (const t of ['flash.start', 'flash.log', 'flash.done']) {
  bus.on(t, (e) => {
    if (t === 'flash.start') con.log('board', `── flash ${e.project ? e.project + ' ' : ''}on ${e.port} ──`, 'sys');
    else if (t === 'flash.log') con.log('board', e.line);
    else con.log('board', e.ok ? `flash done in ${fmtMs(e.durationMs)}` : `flash failed: ${e.error || 'error'}`, e.ok ? 'ok' : 'err');
  });
}
bus.on('serial.data', (e) => con.raw('serial', e.text));
bus.on('serial.closed', (e) => {
  state.serialOpen.delete(e.port);
  con.log('serial', `[serial closed: ${e.port}${e.reason ? ' (' + e.reason + ')' : ''}]`, 'sys');
  con.setSerialOpen(state.serialOpen.size > 0);
});

// ---------------------------------------------------------------- builds
function handleBuildDone(e) {
  if (!e || e.project !== projectName()) return;
  if (e.target === 'esp32') return handleEsp32Done(e);
  if (e.target !== 'wasm') return;
  const key = String(e.buildId);
  if (state.handledBuilds.has(key)) return;
  state.handledBuilds.add(key);
  if (state.handledBuilds.size > 500) state.handledBuilds.delete(state.handledBuilds.values().next().value);
  state.wasmBuilding = false;
  if (state.board && e.board && e.board !== state.board) {
    // A build for another board (e.g. the server's auto-build uses the project's default board).
    maybeRunPending();
    return;
  }
  showDiagnostics(e.diagnostics || []);
  if (e.ok) {
    setStatus('#st-build', `✓ build #${e.buildId} ${fmtMs(e.durationMs)}`, 'ok');
    con.log('build', `build #${e.buildId} ok in ${fmtMs(e.durationMs)}`, 'ok');
  } else {
    setStatus('#st-build', `✗ build #${e.buildId} failed`, 'fail');
    con.log('build', `build #${e.buildId} failed${e.error ? ': ' + e.error : ''}`, 'err');
    saveTimer.cancel();
  }
  if (shouldLoadBuild(e, { project: projectName(), board: state.board, loadedId: state.loadedBuildId })) {
    state.loadedBuildId = key;
    emu.load(e.wasmUrl).then((shown) => {
      const dt = saveTimer.take();
      if (shown && dt != null) {
        state.lastLatency = dt;
        setStatus('#st-latency', `save→frame ${fmtMs(dt)}`, dt < 2000 ? 'fast' : 'slow');
      }
    });
  }
  maybeRunPending();
}

function maybeRunPending() {
  if (state.pendingRun) { state.pendingRun = false; runWasm({ reason: 'pending' }); }
}

function showDiagnostics(diags) {
  const byFile = groupByFile(diags);
  editorMgr?.setDiagnostics(byFile);
  const per = new Map();
  for (const [f, ds] of byFile) per.set(f, summarize(ds));
  tree.setProblems(per);
  con.setProblems(diags);
  const s = summarize(diags);
  $('#st-problems').textContent = diags.length ? `✖ ${s.error}  ⚠ ${s.warning}` : '';
  $('#st-problems').title = 'Show problems';
}

/** Explicit wasm build (Run button, board change, or when the server auto-build won't cover it). */
async function runWasm({ reason = 'run', focusProblems = false } = {}) {
  if (!state.project) return;
  const btn = $('#btn-run');
  if (state.wasmBuilding && reason !== 'run') { state.pendingRun = true; return; }
  btn.classList.add('busy');
  setStatus('#st-build', 'building…', 'running');
  try {
    const res = await api('POST', '/api/build/wasm', { project: projectName(), board: state.board || undefined });
    handleBuildDone({ target: 'wasm', ...res });
    if (focusProblems && res && !res.ok) con.show('problems');
  } catch (err) {
    if (err.code === 'BUSY') { state.pendingRun = true; setStatus('#st-build', 'build queued…', 'running'); }
    else { setStatus('#st-build', `build error: ${err.message}`, 'fail'); con.log('build', `build request failed: ${err.message}`, 'err'); saveTimer.cancel(); }
  } finally {
    btn.classList.remove('busy');
  }
}

/** Does the server's auto-build (project board, then settings board) produce our board? */
function autoBuildCovers() {
  if (!state.settings.autoBuild) return false;
  const serverBoard = state.project?.board || state.settings.board;
  return !serverBoard || serverBoard === state.board;
}

function onSave(path, phase) {
  if (phase === 'start') { if (isSourceFile(path)) saveTimer.markSave(); return; }
  if (phase === 'error') { saveTimer.cancel(); return; }
  if (phase === 'done' && isSourceFile(path)) {
    setStatus('#st-build', 'saved; waiting for build…', 'running');
    if (!autoBuildCovers()) runWasm({ reason: 'save' });
  }
}

// Boards with "target": "linux" (Arduino UNO Q) build a native program and upload over ssh/adb.
const isLinuxBoard = (id = state.board) => state.boards.find((b) => b.id === id)?.target === 'linux';
const boardKind = (id) => (isLinuxBoard(id) ? 'Linux' : 'ESP32');

function handleEsp32Done(e) {
  const key = 'esp32:' + e.buildId;
  if (state.handledBuilds.has(key)) return;
  state.handledBuilds.add(key);
  const sz = e.size ? ` · flash ${fmtBytes(e.size.flash)}${e.size.flashMax ? ' / ' + fmtBytes(e.size.flashMax) : ''}`
    + `${e.size.ram != null ? ` · RAM ${fmtBytes(e.size.ram)}${e.size.ramMax ? ' / ' + fmtBytes(e.size.ramMax) : ''}` : ''}` : '';
  const kind = boardKind(e.board);
  con.log('board', e.ok ? `${kind} build #${e.buildId} ok in ${fmtMs(e.durationMs)}${sz}` : `${kind} build #${e.buildId} failed${e.error ? ': ' + e.error : ''}`, e.ok ? 'ok' : 'err');
  for (const d of e.diagnostics || []) con.log('board', `${d.file}:${d.line}:${d.col}: ${d.severity}: ${d.message}`, d.severity === 'error' ? 'err' : 'warn');
  if (!e.ok && e.diagnostics?.length) showDiagnostics(e.diagnostics);
}

// ---------------------------------------------------------------- projects / boards
function applySettings(s) {
  state.settings = { ...state.settings, ...s };
  $('#auto-build').checked = !!state.settings.autoBuild;
}

async function refreshProjects(select) {
  state.projects = await api('GET', '/api/projects');
  const sel = $('#project-select');
  const groups = {};
  for (const p of state.projects) (groups[p.root] ||= []).push(p);
  sel.replaceChildren(...Object.entries(groups).map(([root, ps]) =>
    h('optgroup', { label: root }, ...ps.map((p) => h('option', { value: p.name }, p.name)))));
  if (select) sel.value = select;
}

async function refreshBoards() {
  state.boards = await api('GET', '/api/boards');
  $('#board-select').replaceChildren(...state.boards.map((b) =>
    h('option', { value: b.id }, `${b.name} (${b.display?.width}×${b.display?.height})${b.verified ? '' : ' *'}`)));
}

async function boardProfile(id) {
  if (!state.profiles.has(id)) state.profiles.set(id, await api('GET', `/api/boards/${enc(id)}`));
  return state.profiles.get(id);
}

let filesTimer = null;
function refreshFilesSoon() { clearTimeout(filesTimer); filesTimer = setTimeout(refreshFiles, 200); }
async function refreshFiles() {
  if (!state.project) return;
  try {
    const files = await api('GET', `/api/projects/${enc(projectName())}/files`);
    state.project.files = files;
    tree.setFiles(projectName(), files);
  } catch (err) { con.log('build', `file list: ${err.message}`, 'err'); }
}

async function openProject(name) {
  if (state.project && editorMgr && !(await editorMgr.closeAll())) {
    $('#project-select').value = projectName();
    return;
  }
  let info;
  try { info = await api('GET', `/api/projects/${enc(name)}`); } catch (err) { toast(`Open project ${name}: ${err.message}`, 'err'); return; }
  state.project = info;
  state.loadedBuildId = null;
  state.pendingRun = false;
  store('project', name);
  $('#project-select').value = name;
  document.title = `${name} · esp32_dev`;
  tree.setFiles(name, info.files || []);
  showDiagnostics([]);
  $('#st-latency').textContent = '';
  const boardIds = state.boards.map((b) => b.id);
  const wanted = store('board.' + name) || info.board || state.settings.board || boardIds[0];
  await selectBoard(boardIds.includes(wanted) ? wanted : boardIds[0], { build: false });
  if (editorMgr) {
    const main = (info.files || []).find((f) => f.path === 'main.cpp') || (info.files || []).find((f) => isSourceFile(f.path));
    if (main) await editorMgr.open(main.path);
  }
  runWasm({ reason: 'open' });
}

async function saveProjectBoard(id) {
  const name = projectName();
  const url = `/api/projects/${encodeURIComponent(name)}/files/e32.json`;
  let meta = {};
  try { const cur = await api('GET', url); if (cur && typeof cur === 'object') meta = cur; } catch { /* no e32.json yet */ }
  meta.board = id;
  await api('PUT', url, JSON.stringify(meta, null, 2) + '\n');
  state.project.board = id;
}

async function selectBoard(id, { build = true } = {}) {
  if (!id) { emu.message('No board profiles found', true); return; }
  state.board = id;
  $('#board-select').value = id;
  if (state.project && build && id !== state.project.board) {
    // A board picked by the user becomes the project's board (e32.json), so the server's
    // auto-build targets it and saves don't need a second, client-side build.
    await saveProjectBoard(id).catch((err) => toast(`Could not save board to e32.json: ${err.message}`, 'err'));
  }
  if (state.project) store('board.' + projectName(), id === state.project.board ? null : id);
  let profile;
  try { profile = await boardProfile(id); } catch (err) { toast(`Board ${id}: ${err.message}`, 'err'); return; }
  $('#emu-board').textContent = `${profile.display?.width}×${profile.display?.height}`;
  // The retro console and the SD tool are ESP32 things.
  for (const b of ['#btn-restore', '#btn-sd']) $(b).hidden = profile.target === 'linux';
  $('#btn-build-board').title = profile.target === 'linux'
    ? 'Compile here for the Linux board (native, SDL2) to check for errors' : 'Compile for the selected ESP32 board (arduino-cli)';
  $('#btn-upload').title = profile.target === 'linux'
    ? 'Send to the Linux board (ssh or adb), build it there and start it' : 'Build and flash to the board over USB';
  state.loadedBuildId = null;
  await emu.setBoard(profile, projectName() || 'default');
  if (build) runWasm({ reason: 'board' });
}

// ---------------------------------------------------------------- board actions
async function withBusy(btn, fn) {
  if (btn.classList.contains('busy')) return;
  btn.classList.add('busy'); btn.disabled = true;
  try { return await fn(); } finally { btn.classList.remove('busy'); btn.disabled = false; }
}
const portOrUndef = () => con.port || undefined;
// The board's port name changes when it is replugged (e.g. usbserial-130 -> usbserial-110), so
// re-read the port list right before talking to the board instead of trusting the page-load list.
async function freshPort() {
  const before = portOrUndef();
  await refreshPorts();
  const now = portOrUndef();
  if (before && now !== before) con.log('board', `port ${before} is gone; using ${now || 'none'}`, 'sys');
  return now;
}
const boardName = (id) => state.boards.find((b) => b.id === id)?.name || null;
function updateDeviceLabel() {
  const port = portOrUndef();
  const n = state.ports.length;
  $('#device-label').textContent = port ? port.replace(/^\/dev\/(cu|tty)\./, '') + (n > 1 ? ` (+${n - 1})` : '') : 'No device';
  $('#btn-devices').classList.toggle('warn', n === 0);
}
/** Devices dialog; applies the choice. Resolves the chosen port, or null if cancelled. */
async function chooseDevice() {
  const r = await openDevicesDialog({ api, current: portOrUndef(), boardName, currentBoard: state.board,
    onLog: (text, kind) => con.log('board', text, kind) });
  if (!r) { await refreshPorts(); return null; }
  store('port', r.port);
  await refreshPorts();
  con.log('board', `device: ${r.port}`, 'sys');
  if (r.boardId && r.boardId !== state.board
    && await confirmModal('Switch board profile', `The device runs firmware for ${boardName(r.boardId)}, but the IDE board is ${boardName(state.board) || state.board}.\n\nSwitch the IDE board to ${boardName(r.boardId)}?`, { confirmLabel: 'Switch' })) {
    await selectBoard(r.boardId);
  }
  return r.port;
}
/**
 * The port for a board action. With several devices plugged in and none picked yet (or the
 * picked one gone), ask first. Resolves null when the user cancels.
 */
async function ensureDevice() {
  const port = await freshPort();
  if (state.ports.length > 1 && store('port') !== port) return chooseDevice();
  return port;
}

async function buildForBoard() {
  await withBusy($('#btn-build-board'), async () => {
    con.show('board');
    const kind = boardKind();
    con.log('board', `building ${projectName()} for ${state.board} (${isLinuxBoard() ? 'native compile check, SDL2' : 'arduino-cli'})…`, 'sys');
    try {
      const res = await api('POST', '/api/build/esp32', { project: projectName(), board: state.board });
      handleEsp32Done({ target: 'esp32', ...res });
      toast(res.ok ? `${kind} build ok` : `${kind} build failed`, res.ok ? 'ok' : 'err');
    } catch (err) { con.log('board', `${kind} build: ${err.message}`, 'err'); toast(err.message, 'err'); }
  });
}

async function upload() {
  const port = await ensureDevice();
  if (port === null) return;
  const ok = await confirmModal('Upload to board', isLinuxBoard()
    ? `Send ${projectName()} to ${port || 'the board'}, build it there and start it?\n\n`
      + 'This stops the esp32_dev app running on the board, if any. The board needs build-essential and libsdl2-dev.'
    : `Build ${projectName()} for ${state.board} and flash it to ${port || 'the first USB serial port'}?\n\n`
      + 'This replaces the firmware on the board (e.g. the retro console). Use "Restore console" to put it back.',
    { confirmLabel: 'Upload' });
  if (!ok) return;
  await withBusy($('#btn-upload'), async () => {
    con.show('board');
    try {
      const res = await api('POST', '/api/flash', { project: projectName(), board: state.board, port });
      con.log('board', res.ok ? `uploaded to ${res.port} in ${fmtMs(res.durationMs)}` : `upload failed${res.error ? ': ' + res.error : ''}`, res.ok ? 'ok' : 'err');
      toast(res.ok ? 'Upload done' : 'Upload failed', res.ok ? 'ok' : 'err');
    } catch (err) { con.log('board', `upload: ${err.message}`, 'err'); toast(`Upload: ${err.message}`, 'err', 6000); }
  });
}

async function restoreConsole() {
  const port = await ensureDevice();
  if (port === null) return;
  const ok = await confirmModal('Restore console firmware',
    `Rebuild and flash the retro console firmware (retro_bt) to ${port || 'the first USB serial port'}?\n\n`
    + 'The app currently on the board will be replaced. This takes a minute or two.',
    { confirmLabel: 'Restore console', danger: true });
  if (!ok) return;
  await withBusy($('#btn-restore'), async () => {
    con.show('board');
    try {
      const res = await api('POST', '/api/flash/console', { port });
      con.log('board', res.ok ? `console restored on ${res.port} in ${fmtMs(res.durationMs)}` : `restore failed${res.error ? ': ' + res.error : ''}`, res.ok ? 'ok' : 'err');
      toast(res.ok ? 'Console restored' : 'Restore failed', res.ok ? 'ok' : 'err');
    } catch (err) { con.log('board', `restore: ${err.message}`, 'err'); toast(`Restore: ${err.message}`, 'err', 6000); }
  });
}

async function copyToSd() {
  await refreshFiles();
  if (await ensureDevice() === null) return;
  const files = state.project?.files || [];
  const list = h('div', { class: 'file-list' }, ...(files.length ? files.map((f) => h('label', {},
    h('input', { type: 'checkbox', value: f.path, checked: f.path.startsWith('assets/') }),
    h('span', {}, f.path), h('span', { class: 'muted' }, fmtBytes(f.size)))) : [h('span', { class: 'muted' }, 'No files')]));
  const body = h('div', {},
    h('p', {}, 'Copy files to the board’s SD card. The board must run the console firmware and show its ROM list screen.'),
    h('div', {}, h('button', { class: 'small', onclick: () => list.querySelectorAll('input').forEach((i) => { i.checked = true; }) }, 'All'), ' ',
      h('button', { class: 'small', onclick: () => list.querySelectorAll('input').forEach((i) => { i.checked = false; }) }, 'None')),
    list, h('p', { class: 'muted' }, `Port: ${portOrUndef() || 'first USB serial port'}`));
  const { value, root } = await showModal({
    title: 'Copy to SD card', body,
    actions: [{ label: 'Cancel', value: false }, { label: 'Copy', value: true, kind: 'primary',
      validate: (r) => (r.querySelector('.file-list input:checked') ? null : 'Select at least one file.') }],
  });
  if (!value) return;
  const chosen = [...root.querySelectorAll('.file-list input:checked')].map((i) => i.value);
  await withBusy($('#btn-sd'), async () => {
    con.show('board');
    con.log('board', `copying ${chosen.length} file(s) to SD…`, 'sys');
    try {
      const res = await api('POST', '/api/sd/put', { project: projectName(), files: chosen, port: portOrUndef() });
      if (res.output) con.log('board', res.output);
      con.log('board', res.ok ? 'SD copy done' : 'SD copy failed', res.ok ? 'ok' : 'err');
      toast(res.ok ? 'Copied to SD' : 'SD copy failed', res.ok ? 'ok' : 'err');
    } catch (err) { con.log('board', `SD: ${err.message}`, 'err'); toast(`SD: ${err.message}`, 'err', 6000); }
  });
}

async function refreshPorts() {
  try {
    const ports = await api('GET', '/api/ports');
    state.ports = ports;
    con.setPorts(ports, store('port'));
  } catch (err) { state.ports = []; con.setPorts([]); con.log('serial', `ports: ${err.message}`, 'err'); }
  updateDeviceLabel();
}
async function serialOpen(port, baud) {
  await freshPort();
  port = portOrUndef();
  try {
    const res = await api('POST', '/api/serial/open', { port: port || undefined, baud });
    state.serialOpen.add(res.port);
    con.setSerialOpen(true);
    con.log('serial', `[serial open: ${res.port} @ ${baud}]`, 'sys');
  } catch (err) { con.log('serial', `open: ${err.message}`, 'err'); }
}
async function serialClose(port) {
  try {
    await api('POST', '/api/serial/close', { port: port || undefined });
    if (port) state.serialOpen.delete(port); else state.serialOpen.clear();
    con.setSerialOpen(state.serialOpen.size > 0);
    con.log('serial', `[serial close requested: ${port || 'default port'}]`, 'sys');
  } catch (err) { con.log('serial', `close: ${err.message}`, 'err'); }
}

// ---------------------------------------------------------------- new project / file
async function newProject() {
  const nameIn = h('input', { type: 'text', placeholder: 'my-game', autocomplete: 'off', spellcheck: false });
  const fromSel = h('select', {}, ...state.projects.map((p) => h('option', { value: p.name }, p.name)));
  fromSel.value = state.projects.some((p) => p.name === 'hello') ? 'hello' : projectName();
  const boardSel = h('select', {}, ...state.boards.map((b) => h('option', { value: b.id }, b.name)));
  boardSel.value = state.board || '';
  const { value } = await showModal({
    title: 'New project',
    body: h('div', {}, h('label', { class: 'row' }, h('span', {}, 'Name'), nameIn),
      h('label', { class: 'row' }, h('span', {}, 'Copy of'), fromSel),
      h('label', { class: 'row' }, h('span', {}, 'Board'), boardSel),
      h('p', { class: 'muted' }, 'Lowercase letters, digits, - and _. Created under projects/.')),
    actions: [{ label: 'Cancel', value: false }, { label: 'Create', value: true, kind: 'primary',
      validate: () => (/^[a-z0-9][a-z0-9_-]{0,47}$/.test(nameIn.value) ? (state.projects.some((p) => p.name === nameIn.value) ? 'That name is taken.' : null)
        : 'Use lowercase letters, digits, - and _ (max 48).') }],
  });
  if (!value) return;
  try {
    await api('POST', '/api/projects', { name: nameIn.value, from: fromSel.value, board: boardSel.value });
    await refreshProjects();
    await openProject(nameIn.value);
    toast(`Created ${nameIn.value}`, 'ok');
  } catch (err) { toast(`Create project: ${err.message}`, 'err', 6000); }
}

async function newFile() {
  if (!state.project) return;
  const pathIn = h('input', { type: 'text', placeholder: 'game.h', autocomplete: 'off', spellcheck: false });
  const { value } = await showModal({
    title: 'New file', body: h('div', {}, h('label', { class: 'row' }, h('span', {}, 'Path'), pathIn)),
    actions: [{ label: 'Cancel', value: false }, { label: 'Create', value: true, kind: 'primary',
      validate: () => (!pathIn.value.trim() || /(^|\/)\.\.(\/|$)|^\//.test(pathIn.value) ? 'Enter a relative path inside the project.'
        : tree.files.some((f) => f.path === pathIn.value.trim()) ? 'That file exists.' : null) }],
  });
  if (!value) return;
  const path = normPath(pathIn.value.trim());
  try {
    await api('PUT', `/api/projects/${enc(projectName())}/files/${encodePath(path)}`, '');
    await refreshFiles();
    if (isTextFile(path)) editorMgr?.open(path);
  } catch (err) { toast(`New file: ${err.message}`, 'err'); }
}

async function gotoLocation(d) {
  if (!editorMgr || !d?.file) return;
  const f = normPath(d.file);
  if (!tree.files.some((x) => x.path === f)) { toast(`${d.file} is outside the project`); return; }
  await editorMgr.open(f, { line: d.line, col: d.col || 1 });
}

// ---------------------------------------------------------------- toolbar wiring
$('#project-select').addEventListener('change', (e) => openProject(e.target.value));
$('#board-select').addEventListener('change', (e) => selectBoard(e.target.value));
$('#btn-new-project').addEventListener('click', newProject);
$('#btn-new-file').addEventListener('click', newFile);
$('#btn-refresh-tree').addEventListener('click', refreshFiles);
$('#btn-run').addEventListener('click', async () => { if (editorMgr?.dirtyPaths().length) await editorMgr.saveAll(); runWasm({ reason: 'run', focusProblems: true }); });
$('#btn-build-board').addEventListener('click', buildForBoard);
$('#btn-devices').addEventListener('click', () => chooseDevice());
$('#btn-upload').addEventListener('click', upload);
$('#btn-restore').addEventListener('click', restoreConsole);
$('#btn-sd').addEventListener('click', copyToSd);
$('#st-problems').addEventListener('click', () => con.show('problems'));
$('#auto-build').addEventListener('change', async (e) => {
  try { applySettings(await api('PUT', '/api/settings', { autoBuild: e.target.checked })); }
  catch (err) { toast(`Settings: ${err.message}`, 'err'); e.target.checked = !e.target.checked; }
});
$('#emu-pause').addEventListener('click', (e) => { e.currentTarget.textContent = emu.togglePause() ? 'Resume' : 'Pause'; });
$('#emu-restart').addEventListener('click', () => { emu.restart(); $('#emu-pause').textContent = 'Pause'; emu.focus(); });
const realisticIn = $('#emu-realistic'), overlayIn = $('#emu-overlay'), scaleSel = $('#emu-scale');
realisticIn.checked = !!store('emu.realistic'); overlayIn.checked = !!store('emu.overlay'); scaleSel.value = store('emu.scale') || 'auto';
emu.setRealistic(realisticIn.checked); emu.setOverlay(overlayIn.checked); emu.setScale(scaleSel.value);
realisticIn.addEventListener('change', () => { emu.setRealistic(realisticIn.checked); store('emu.realistic', realisticIn.checked); });
overlayIn.addEventListener('change', () => { emu.setOverlay(overlayIn.checked); store('emu.overlay', overlayIn.checked); });
scaleSel.addEventListener('change', () => { emu.setScale(scaleSel.value); store('emu.scale', scaleSel.value); });

// Global shortcuts (capture phase so they work even while the emulator has focus).
window.addEventListener('keydown', (e) => {
  if (modalOpen()) return;
  const mod = e.metaKey || e.ctrlKey;
  if (mod && !e.shiftKey && !e.altKey && e.key.toLowerCase() === 's') {
    e.preventDefault(); e.stopPropagation();
    editorMgr?.save();
  } else if (mod && e.key === 'Enter') {
    e.preventDefault(); e.stopPropagation();
    $('#btn-run').click();
  }
}, true);

// ---------------------------------------------------------------- chat panel
// The chat panel dispatches a bubbling 'e32-open-file' ({project, path}) when a changed file is clicked.
$('#chat').addEventListener('e32-open-file', async (e) => {
  const { project, path } = e.detail || {};
  if (!path) return;
  if (project && project !== projectName()) {
    if (!state.projects.some((p) => p.name === project)) return;
    await openProject(project);
    if (projectName() !== project) return;
  }
  editorMgr?.open(path);
});

async function mountChat() {
  const el = $('#chat');
  try {
    const mod = await import('./chat/chat-panel.js');
    el.replaceChildren();
    mod.mountChatPanel(el, { getProject: projectName, api, events });
  } catch (err) {
    el.replaceChildren(h('div', { class: 'placeholder' }, 'Chat panel unavailable', h('br'),
      h('span', { class: 'muted', style: 'font-size:11px' }, String(err.message || err))));
    console.warn('[ide] chat panel:', err);
  }
}

// ---------------------------------------------------------------- boot
async function boot() {
  mountChat();
  const monacoP = loadMonaco().catch((err) => { $('#editor').replaceChildren(h('div', { class: 'placeholder' }, `Monaco failed to load: ${err.message || err}`)); throw err; });
  try {
    const [settings] = await Promise.all([api('GET', '/api/settings').catch(() => null), refreshBoards(), refreshProjects()]);
    if (settings) applySettings(settings);
  } catch (err) {
    toast(`Server not reachable: ${err.message}`, 'err', 8000);
    emu.message(`Server not reachable: ${err.message}`, true);
    return;
  }
  refreshPorts();
  window.addEventListener('focus', () => refreshPorts());  // e.g. after replugging the board
  api('GET', '/api/health').then((hl) => {
    const missing = Object.entries(hl.tools || {}).filter(([, v]) => !v).map(([k]) => k);
    if (missing.length) con.log('build', `[ide] tools missing on the server: ${missing.join(', ')}`, 'warn');
  }).catch(() => {});
  try {
    const monaco = await monacoP;
    editorMgr = createEditorManager({
      monaco, el: $('#editor'), tabsEl: $('#tabs'), conflictEl: $('#conflict-bar'), api, getProject: projectName,
      onSave, onRun: () => $('#btn-run').click(),
      onDirtyChange: (paths) => tree.setDirty(paths),
      onActiveChange: (path) => tree.setActive(path),
      onCursor: (p) => { $('#st-cursor').textContent = `Ln ${p.lineNumber}, Col ${p.column}`; },
    });
    registerE32LanguageHelp(monaco);
  } catch { /* message already shown; the rest of the IDE still works */ }
  const saved = store('project');
  const names = state.projects.map((p) => p.name);
  const first = names.includes(saved) ? saved : names.includes('hello') ? 'hello' : names[0];
  if (first) await openProject(first);
  else emu.message('No projects yet. Create one with +.');
}

// Handy for debugging and browser-driven tests.
window.e32Ide = { api, bus, state, emu, get editor() { return editorMgr; }, runWasm, openProject, selectBoard, chooseDevice };
boot();
