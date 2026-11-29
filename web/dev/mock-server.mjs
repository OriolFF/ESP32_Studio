#!/usr/bin/env node
// Development mock of the esp32_dev server (subset of server/API.md) for working on web/.
// Binds 127.0.0.1 only. Projects are COPIES of examples/* in a temp folder, so the repo is
// never modified. Builds are fake (unless --real-build and hal/wasm/build_app.mjs exists): the
// "app.wasm" is JSON the fake runtime (web/dev/fake-runtime.js) draws. Board actions (flash,
// SD, serial) are simulated; nothing touches real hardware.
//
//   node web/dev/mock-server.mjs [--port 5179] [--fake-runtime] [--real-build] [--dir <work dir>]
//
// --fake-runtime  serve web/dev/fake-runtime.js as /runtime/e32-runtime.js even if the real one exists
// --real-build    run hal/wasm/build_app.mjs for wasm builds (needs em++ and the real runtime)
import http from 'node:http';
import fs from 'node:fs';
import fsp from 'node:fs/promises';
import path from 'node:path';
import os from 'node:os';
import { spawn } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { WebSocketServer } from 'ws';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const args = process.argv.slice(2);
const flag = (n) => args.includes(n);
const opt = (n, d) => { const i = args.indexOf(n); return i >= 0 ? args[i + 1] : d; };
const PORT = +(opt('--port') || process.env.E32_PORT || 5179);
const WORK = path.resolve(opt('--dir') || path.join(os.tmpdir(), `e32-mock-${process.pid}`));
const realRuntime = fs.existsSync(path.join(ROOT, 'runtime/e32-runtime.js')) && !flag('--fake-runtime');
const realBuild = flag('--real-build') && fs.existsSync(path.join(ROOT, 'hal/wasm/build_app.mjs'));

const PROJ_ROOT = path.join(WORK, 'projects');
const EX_ROOT = path.join(WORK, 'examples');
const ART = path.join(WORK, 'artifacts');
const NAME_RE = /^[a-z0-9][a-z0-9_-]{0,47}$/;
const settings = { autoBuild: true, debounceMs: 150, board: 'fnk0114s' };
let buildCounter = 0;

// ---------------------------------------------------------------- setup
await fsp.mkdir(PROJ_ROOT, { recursive: true });
await fsp.mkdir(ART, { recursive: true });
if (!fs.existsSync(EX_ROOT)) await fsp.cp(path.join(ROOT, 'examples'), EX_ROOT, { recursive: true });

// ---------------------------------------------------------------- events
const clients = new Set();
function emit(evt) {
  const msg = JSON.stringify({ ...evt, ts: Date.now() });
  for (const ws of clients) if (ws.readyState === 1) ws.send(msg);
}

// ---------------------------------------------------------------- projects
function findProject(name) {
  if (!NAME_RE.test(name || '')) return null;
  for (const [root, dir] of [['examples', EX_ROOT], ['projects', PROJ_ROOT]]) {
    const d = path.join(dir, name);
    if (fs.existsSync(path.join(d, 'main.cpp')) || fs.existsSync(path.join(d, 'e32.json'))) return { name, root, dir: d };
  }
  return null;
}
async function projectBoard(p) {
  try { return JSON.parse(await fsp.readFile(path.join(p.dir, 'e32.json'), 'utf8')).board || null; } catch { return null; }
}
async function listProjects() {
  const out = [];
  for (const [root, dir] of [['examples', EX_ROOT], ['projects', PROJ_ROOT]]) {
    for (const name of (await fsp.readdir(dir).catch(() => [])).sort()) {
      const p = findProject(name);
      if (p && p.root === root) out.push({ name, root, board: (await projectBoard(p)) || settings.board });
    }
  }
  return out;
}
async function listFiles(dir, rel = '') {
  const out = [];
  for (const ent of await fsp.readdir(path.join(dir, rel), { withFileTypes: true })) {
    if (ent.name.startsWith('.') || (rel === '' && ent.name === 'build')) continue;
    const r = rel ? `${rel}/${ent.name}` : ent.name;
    if (ent.isDirectory()) out.push(...await listFiles(dir, r));
    else { const st = await fsp.stat(path.join(dir, r)); out.push({ path: r, size: st.size, mtime: st.mtimeMs }); }
  }
  return out.sort((a, b) => a.path.localeCompare(b.path));
}
function safeJoin(dir, rel) {
  const full = path.resolve(dir, rel);
  if (!rel || path.isAbsolute(rel) || (full !== dir && !full.startsWith(dir + path.sep))) throw httpErr(400, 'PATH_OUTSIDE_PROJECT', 'path outside project');
  return full;
}

// ---------------------------------------------------------------- builds
const busy = new Set();
let e32Protos = null;
function knownApi() {
  if (!e32Protos) {
    const src = fs.readFileSync(path.join(ROOT, 'hal/include/e32.h'), 'utf8');
    e32Protos = new Set([...src.matchAll(/\b(e32_\w+)\s*\(/g)].map((m) => m[1]));
  }
  return e32Protos;
}
const COLORS = { E32_BLACK: [0, 0, 0], E32_WHITE: [255, 255, 255], E32_RED: [255, 0, 0], E32_GREEN: [0, 255, 0], E32_BLUE: [0, 0, 255],
  E32_YELLOW: [255, 255, 0], E32_CYAN: [0, 255, 255], E32_MAGENTA: [255, 0, 255], E32_ORANGE: [255, 165, 0], E32_GRAY: [128, 128, 128], E32_DARKGRAY: [64, 64, 64] };
const color = (s) => {
  s = String(s || '').trim();
  const m = /E32_RGB\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)/.exec(s);
  if (m) return [+m[1], +m[2], +m[3]];
  return COLORS[s] || null;
};

async function fakeCompile(p, sources) {
  const diagnostics = [];
  const scene = { fake: true, clear: [0, 0, 0], texts: [], ball: { r: 14, color: [255, 255, 0], vx: 120, vy: 90 } };
  const api = knownApi();
  for (const file of sources) {
    const src = await fsp.readFile(path.join(p.dir, file), 'utf8');
    const lines = src.split('\n');
    let depth = 0;
    lines.forEach((line, i) => {
      const code = line.replace(/\/\/.*$/, '');
      let m = /#error\s*(.*)/.exec(code);
      if (m) diagnostics.push({ file, line: i + 1, col: code.indexOf('#error') + 1, severity: 'error', message: m[1] || '#error' });
      for (const mm of code.matchAll(/\b(e32_\w+)\s*\(/g)) {
        if (!api.has(mm[1])) diagnostics.push({ file, line: i + 1, col: mm.index + 1, severity: 'error', message: `use of undeclared identifier '${mm[1]}'; did you mean an e32.h function?` });
      }
      if (/WARN_ME/.test(code)) diagnostics.push({ file, line: i + 1, col: code.indexOf('WARN_ME') + 1, severity: 'warning', message: 'mock warning (WARN_ME)' });
      for (const ch of code) depth += ch === '{' ? 1 : ch === '}' ? -1 : 0;
      if ((m = /e32_clear\((.*)\)\s*;/.exec(code))) scene.clear = color(m[1]) || scene.clear;
      if ((m = /e32_draw_text\(\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*"((?:[^"\\]|\\.)*)"\s*,\s*([^,]+(?:\([^)]*\))?)\s*,[^,]*,\s*(\d+)\s*\)/.exec(code)))
        scene.texts.push({ x: +m[1], y: +m[2], text: m[3], color: color(m[4]) || [255, 255, 255], scale: +m[5] });
      if ((m = /static\s+e32_color\s+ball_color\s*=\s*([^;]+);/.exec(code))) scene.ball.color = color(m[1]) || scene.ball.color;
      if ((m = /static\s+const\s+int\s+R\s*=\s*(\d+)/.exec(code))) scene.ball.r = +m[1];
      if ((m = /vx\s*=\s*(-?[\d.]+)\s*,\s*vy\s*=\s*(-?[\d.]+)/.exec(code))) { scene.ball.vx = +m[1]; scene.ball.vy = +m[2]; }
    });
    if (depth !== 0) diagnostics.push({ file, line: lines.length, col: 1, severity: 'error', message: depth > 0 ? "expected '}' at end of input" : "extraneous closing brace ('}')" });
  }
  return { diagnostics, scene };
}

function runRealBuild(p, board, out, buildId) {
  return new Promise((resolve) => {
    const child = spawn(process.execPath, [path.join(ROOT, 'hal/wasm/build_app.mjs'), '--project', p.dir,
      '--board', path.join(ROOT, 'boards', `${board}.json`), '--out', out, '--json'], { cwd: ROOT });
    const diagnostics = []; let last = '';
    const onLine = (stream) => (buf) => {
      for (const line of buf.toString().split('\n').filter(Boolean)) {
        if (stream === 'stdout') last = line;
        emit({ type: 'build.log', buildId, stream, line });
        const m = /^(.+?):(\d+):(?:(\d+):)?\s*(fatal error|error|warning|note):\s*(.*)$/.exec(line);
        if (m) {
          const abs = path.resolve(ROOT, m[1]);
          const file = abs.startsWith(p.dir + path.sep) ? path.relative(p.dir, abs) : m[1];
          diagnostics.push({ file, line: +m[2], col: +(m[3] || 0), severity: m[4] === 'fatal error' ? 'error' : m[4], message: m[5] });
        }
      }
    };
    child.stdout.on('data', onLine('stdout'));
    child.stderr.on('data', onLine('stderr'));
    child.on('close', (code) => resolve({ ok: code === 0, diagnostics, last }));
  });
}

async function buildWasm(projectName, board, reason) {
  const p = findProject(projectName);
  if (!p) throw httpErr(404, 'NOT_FOUND', 'no such project');
  board = board || (await projectBoard(p)) || settings.board;
  if (!fs.existsSync(path.join(ROOT, 'boards', `${board}.json`))) throw httpErr(404, 'NOT_FOUND', `no board ${board}`);
  const key = `${projectName}:wasm`;
  if (busy.has(key)) throw httpErr(409, 'BUSY', 'build running');
  busy.add(key);
  const buildId = String(++buildCounter);
  const t0 = Date.now();
  emit({ type: 'build.start', buildId, target: 'wasm', project: projectName, board, reason });
  try {
    const out = path.join(ART, projectName, board);
    await fsp.mkdir(out, { recursive: true });
    const sources = (await listFiles(p.dir)).map((f) => f.path).filter((f) => /\.(c|cpp)$/.test(f));
    let ok, diagnostics;
    if (realBuild) {
      ({ ok, diagnostics } = await runRealBuild(p, board, out, buildId));
    } else {
      emit({ type: 'build.log', buildId, stream: 'stdout', line: `em++ -O2 -DE32_BOARD_W=... ${sources.join(' ')} (mock)` });
      const r = await fakeCompile(p, sources);
      diagnostics = r.diagnostics;
      await new Promise((res) => setTimeout(res, 120 + Math.random() * 120)); // pretend compile time
      for (const d of diagnostics) emit({ type: 'build.log', buildId, stream: 'stderr', line: `${d.file}:${d.line}:${d.col}: ${d.severity}: ${d.message}` });
      ok = !diagnostics.some((d) => d.severity === 'error');
      if (ok) await fsp.writeFile(path.join(out, 'app.wasm'), JSON.stringify({ ...r.scene, buildId }));
    }
    const res = { ok, buildId, target: 'wasm', project: projectName, board, durationMs: Date.now() - t0, diagnostics };
    if (ok) res.wasmUrl = `/artifacts/${projectName}/${board}/app.wasm?b=${buildId}`;
    emit({ type: 'build.done', ...res });
    return res;
  } finally { busy.delete(key); }
}

const autoTimers = new Map();
async function scheduleAuto(projectName, rel) {
  if (!settings.autoBuild || !/\.(c|cpp|h|hpp)$/.test(rel)) return;
  clearTimeout(autoTimers.get(projectName));
  autoTimers.set(projectName, setTimeout(async function go() {
    try { await buildWasm(projectName, null, 'auto'); }
    catch (err) { if (err.code === 'BUSY') autoTimers.set(projectName, setTimeout(go, 100)); }
  }, settings.debounceMs));
}

// disk watching (source: "disk"); ignore our own API writes for a moment
const recentApiWrites = new Map();
for (const [root, dir] of [['examples', EX_ROOT], ['projects', PROJ_ROOT]]) {
  fs.watch(dir, { recursive: true }, (ev, fname) => {
    if (!fname) return;
    const parts = fname.split(path.sep);
    const project = parts.shift();
    const rel = parts.join('/');
    if (!rel || rel.split('/').some((s) => s.startsWith('.')) || rel.startsWith('build/')) return;
    const k = `${project}/${rel}`;
    if (Date.now() - (recentApiWrites.get(k) || 0) < 500) return;
    clearTimeout(watchTimers.get(k));
    watchTimers.set(k, setTimeout(() => {
      const full = path.join(dir, project, ...parts);
      const exists = fs.existsSync(full);
      emit({ type: 'file.changed', project, path: rel, source: 'disk', ...(exists ? { mtime: fs.statSync(full).mtimeMs } : { deleted: true }) });
      scheduleAuto(project, rel);
    }, 60));
  });
}
const watchTimers = new Map();

// ---------------------------------------------------------------- fake hardware
const FAKE_PORT = '/dev/cu.usbserial-MOCK';
const serialTimers = new Map();
async function fakeFlash(project, port) {
  const flashId = String(Date.now());
  emit({ type: 'flash.start', flashId, project, port });
  for (const line of ['esptool.py v4.6 (mock)', 'Connecting....', 'Writing at 0x00010000... (50 %)', 'Writing at 0x00020000... (100 %)', 'Hard resetting via RTS pin...']) {
    await new Promise((r) => setTimeout(r, 150));
    emit({ type: 'flash.log', flashId, port, line });
  }
  emit({ type: 'flash.done', flashId, port, ok: true, durationMs: 750 });
  return { ok: true, durationMs: 750, port };
}

// ---------------------------------------------------------------- chat (canned)
let runCounter = 0;
function fakeChat(project, message, sessionId) {
  const runId = `r${++runCounter}`;
  const sid = sessionId || `mock-session-${runCounter}`;
  setTimeout(async () => {
    emit({ type: 'chat.start', runId, project, sessionId: sid });
    for (const w of `(mock) You said: "${message}". I would edit main.cpp now.`.split(' ')) {
      await new Promise((r) => setTimeout(r, 40));
      emit({ type: 'chat.delta', runId, text: w + ' ' });
    }
    emit({ type: 'chat.done', runId, sessionId: sid, ok: true, filesChanged: [] });
  }, 50);
  return runId;
}

// ---------------------------------------------------------------- http
function httpErr(status, code, message) { const e = new Error(message); e.status = status; e.code = code; return e; }
const MIME = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8', '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8', '.json': 'application/json', '.wasm': 'application/wasm', '.svg': 'image/svg+xml',
  '.ttf': 'font/ttf', '.png': 'image/png', '.h': 'text/plain; charset=utf-8', '.cpp': 'text/plain; charset=utf-8',
  '.c': 'text/plain; charset=utf-8', '.md': 'text/markdown; charset=utf-8', '.txt': 'text/plain; charset=utf-8', '.csv': 'text/csv' };
const send = (res, status, body, headers = {}) => {
  const isBuf = Buffer.isBuffer(body) || typeof body === 'string';
  res.writeHead(status, { 'Content-Type': isBuf ? 'text/plain; charset=utf-8' : 'application/json', 'Cache-Control': 'no-store', ...headers });
  res.end(isBuf ? body : JSON.stringify(body));
};
async function readBody(req) { const chunks = []; for await (const c of req) chunks.push(c); return Buffer.concat(chunks); }
async function json(req) { const b = await readBody(req); try { return b.length ? JSON.parse(b) : {}; } catch { throw httpErr(400, 'BAD_REQUEST', 'bad json'); } }

async function serveFile(res, file, extraHeaders = {}) {
  try {
    const st = await fsp.stat(file);
    if (!st.isFile()) throw new Error();
    let type = MIME[path.extname(file)] || 'application/octet-stream';
    if (file.endsWith('app.wasm') && !realBuild) type = 'application/octet-stream';
    res.writeHead(200, { 'Content-Type': type, 'Cache-Control': 'no-store', ...extraHeaders });
    fs.createReadStream(file).pipe(res);
  } catch { send(res, 404, { error: 'not found', code: 'NOT_FOUND' }); }
}
const under = (base, rel) => { const f = path.resolve(base, '.' + path.sep + rel); return f.startsWith(base) ? f : null; };

async function handleApi(req, res, url) {
  const parts = url.pathname.split('/').slice(2).map(decodeURIComponent); // after /api
  const m = req.method;
  const [a, b, c] = parts;
  if (a === 'health') return send(res, 200, { ok: true, version: 1, tools: { emcc: realBuild, arduinoCli: false, claude: false }, mock: true });
  if (a === 'settings') {
    if (m === 'PUT') { Object.assign(settings, await json(req)); }
    return send(res, 200, settings);
  }
  if (a === 'boards') {
    const files = (await fsp.readdir(path.join(ROOT, 'boards'))).filter((f) => f.endsWith('.json') && f !== 'schema.json');
    const boards = files.map((f) => JSON.parse(fs.readFileSync(path.join(ROOT, 'boards', f), 'utf8')));
    if (!b) return send(res, 200, boards.map((x) => ({ id: x.id, name: x.name, verified: !!x.verified, display: { width: x.display.width, height: x.display.height } })));
    const one = boards.find((x) => x.id === b);
    return one ? send(res, 200, one) : send(res, 404, { error: 'no board', code: 'NOT_FOUND' });
  }
  if (a === 'projects') {
    if (!b) {
      if (m === 'GET') return send(res, 200, await listProjects());
      if (m === 'POST') {
        const body = await json(req);
        if (!NAME_RE.test(body.name || '')) throw httpErr(400, 'BAD_REQUEST', 'bad name');
        if (findProject(body.name)) throw httpErr(409, 'CONFLICT', 'exists');
        const from = findProject(body.from || 'hello');
        if (!from) throw httpErr(404, 'NOT_FOUND', 'no source project');
        const dir = path.join(PROJ_ROOT, body.name);
        await fsp.cp(from.dir, dir, { recursive: true });
        await fsp.writeFile(path.join(dir, 'e32.json'), JSON.stringify({ name: body.name, board: body.board || settings.board }, null, 2));
        await fsp.writeFile(path.join(dir, 'CLAUDE.md'), `# ${body.name}\n\n(mock CLAUDE.md)\n`);
        return send(res, 201, { name: body.name, root: 'projects' });
      }
    }
    const p = findProject(b);
    if (!p) throw httpErr(404, 'NOT_FOUND', 'no such project');
    if (!c) return send(res, 200, { name: p.name, root: p.root, board: (await projectBoard(p)) || settings.board, files: await listFiles(p.dir) });
    if (c === 'rename' && m === 'POST') {
      const body = await json(req);
      await fsp.rename(safeJoin(p.dir, body.from), safeJoin(p.dir, body.to));
      return send(res, 200, { ok: true });
    }
    if (c === 'files') {
      const rel = parts.slice(3).join('/');
      if (!rel) return send(res, 200, await listFiles(p.dir));
      const full = safeJoin(p.dir, rel);
      if (m === 'GET') {
        let st; try { st = await fsp.stat(full); } catch { throw httpErr(404, 'NOT_FOUND', 'no such file'); }
        return serveFile(res, full, { ETag: `"${Math.round(st.mtimeMs)}-${st.size}"` });
      }
      if (m === 'PUT') {
        const data = await readBody(req);
        recentApiWrites.set(`${p.name}/${rel}`, Date.now());
        await fsp.mkdir(path.dirname(full), { recursive: true });
        await fsp.writeFile(full, data);
        const st = await fsp.stat(full);
        emit({ type: 'file.changed', project: p.name, path: rel, source: 'api', mtime: st.mtimeMs });
        scheduleAuto(p.name, rel);
        return send(res, 200, { path: rel, size: st.size, mtime: st.mtimeMs });
      }
      if (m === 'DELETE') {
        recentApiWrites.set(`${p.name}/${rel}`, Date.now());
        await fsp.rm(full);
        emit({ type: 'file.changed', project: p.name, path: rel, source: 'api', deleted: true });
        return send(res, 200, { ok: true });
      }
    }
  }
  if (a === 'build' && m === 'POST') {
    const body = await json(req);
    if (b === 'wasm') return send(res, 200, await buildWasm(body.project, body.board, 'api'));
    if (b === 'esp32') {
      const buildId = String(++buildCounter);
      const board = body.board || settings.board;
      emit({ type: 'build.start', buildId, target: 'esp32', project: body.project, board, reason: 'api' });
      for (const line of ['arduino-cli compile (mock)', 'Sketch uses 1032456 bytes (49%) of program storage space.']) {
        await new Promise((r) => setTimeout(r, 200));
        emit({ type: 'build.log', buildId, stream: 'stdout', line });
      }
      const r = { ok: true, buildId, target: 'esp32', project: body.project, board, durationMs: 400, diagnostics: [],
        size: { flash: 1032456, flashMax: 2097152, ram: 61234, ramMax: 327680 } };
      emit({ type: 'build.done', ...r });
      return send(res, 200, r);
    }
  }
  if (a === 'ports') return send(res, 200, [{ path: FAKE_PORT, likely: true }, { path: '/dev/cu.Bluetooth-Incoming-Port', likely: false }]);
  if (a === 'flash' && m === 'POST') {
    const body = await json(req);
    if (b === 'console') return send(res, 200, await fakeFlash(undefined, body.port || FAKE_PORT));
    return send(res, 200, await fakeFlash(body.project, body.port || FAKE_PORT));
  }
  if (a === 'serial' && m === 'POST') {
    const body = await json(req);
    const port = body.port || FAKE_PORT;
    if (b === 'open') {
      clearInterval(serialTimers.get(port));
      let n = 0;
      serialTimers.set(port, setInterval(() => {
        const text = `[mock] fps=${58 + (n % 3)} heap=${41000 - n}\n`;
        n++;
        // split in two to exercise partial-line handling
        emit({ type: 'serial.data', port, text: text.slice(0, 7) });
        emit({ type: 'serial.data', port, text: text.slice(7) });
      }, 1000));
      return send(res, 200, { ok: true, port });
    }
    if (b === 'close') { clearInterval(serialTimers.get(port)); serialTimers.delete(port); emit({ type: 'serial.closed', port, reason: 'closed' }); return send(res, 200, { ok: true }); }
    if (b === 'write') { emit({ type: 'serial.data', port, text: `> ${body.data}` }); return send(res, 200, { ok: true }); }
  }
  if (a === 'sd') {
    if (b === 'put') { const body = await json(req); return send(res, 200, { ok: true, output: (body.files || []).map((f) => `put ${f} -> /${f.split('/').pop()} (mock)`).join('\n') }); }
    if (b === 'ls') return send(res, 200, { ok: true, output: 'nes/\ngb/\n(mock)' });
  }
  if (a === 'chat') {
    if (!b && m === 'POST') { const body = await json(req); return send(res, 202, { runId: fakeChat(body.project, body.message, body.sessionId) }); }
    if (b === 'stop') { const body = await json(req); emit({ type: 'chat.done', runId: body.runId, ok: false, stopped: true, filesChanged: [] }); return send(res, 200, { ok: true }); }
    if (b === 'sessions') return send(res, 200, []);
  }
  throw httpErr(404, 'NOT_FOUND', `no route ${m} ${url.pathname}`);
}

const server = http.createServer(async (req, res) => {
  const url = new URL(req.url, 'http://127.0.0.1');
  try {
    if (url.pathname.startsWith('/api/')) return await handleApi(req, res, url);
    const p = decodeURIComponent(url.pathname);
    if (p.startsWith('/vendor/monaco/')) return serveFile(res, under(path.join(ROOT, 'node_modules/monaco-editor/min'), p.slice('/vendor/monaco/'.length)));
    if (p === '/runtime/e32-runtime.js' && !realRuntime) return serveFile(res, path.join(ROOT, 'web/dev/fake-runtime.js'));
    if (p.startsWith('/runtime/')) return serveFile(res, under(path.join(ROOT, 'runtime'), p.slice('/runtime/'.length)));
    if (p === '/hal/include/e32.h') return serveFile(res, path.join(ROOT, 'hal/include/e32.h'));
    if (p.startsWith('/boards/')) return serveFile(res, under(path.join(ROOT, 'boards'), p.slice('/boards/'.length)));
    if (p.startsWith('/artifacts/')) return serveFile(res, under(ART, p.slice('/artifacts/'.length)));
    const rel = p === '/' ? 'index.html' : p.slice(1);
    return serveFile(res, under(path.join(ROOT, 'web'), rel));
  } catch (err) {
    if (!err.status) console.error(err);
    send(res, err.status || 500, { error: err.message, code: err.code || 'FAILED' });
  }
});

const wss = new WebSocketServer({ noServer: true });
server.on('upgrade', (req, socket, head) => {
  if (new URL(req.url, 'http://x').pathname !== '/events') return socket.destroy();
  wss.handleUpgrade(req, socket, head, (ws) => {
    clients.add(ws);
    ws.send(JSON.stringify({ type: 'hello', version: 1, settings, ts: Date.now() }));
    ws.on('message', (d) => { try { if (JSON.parse(d).type === 'ping') ws.send(JSON.stringify({ type: 'pong', ts: Date.now() })); } catch {} });
    ws.on('close', () => clients.delete(ws));
  });
});

server.listen(PORT, '127.0.0.1', () => {
  console.log(`esp32_dev MOCK server on http://127.0.0.1:${PORT}`);
  console.log(`  work dir (copies of examples/): ${WORK}`);
  console.log(`  runtime: ${realRuntime ? 'real runtime/' : 'web/dev/fake-runtime.js'}   builds: ${realBuild ? 'real hal/wasm/build_app.mjs' : 'fake'}`);
});
const shutdown = () => { server.close(); for (const ws of clients) ws.terminate(); process.exit(0); };
process.on('SIGINT', shutdown);
process.on('SIGTERM', shutdown);
