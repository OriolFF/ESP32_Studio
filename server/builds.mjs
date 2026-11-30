// wasm / board builds: spawning the build scripts, diagnostics, coalescing, artifacts.
// The "esp32" target is the board build: hal/esp32/build_app.mjs, or hal/linux/build_app.mjs for
// a profile with "target": "linux" (both take the same arguments).
import fs from 'node:fs';
import fsp from 'node:fs/promises';
import path from 'node:path';
import { spawn } from 'node:child_process';
import { lineSplitter, stripAnsi } from './util.mjs';

const DIAG_RE = /^(.+?):(\d+)(?::(\d+))?:\s+(fatal error|error|warning|note):\s*(.*)$/;

/** Parse one GCC/Clang diagnostic line, or null. */
export function parseDiagnosticLine(line, { projectDir, cwd } = {}) {
  const m = DIAG_RE.exec(stripAnsi(line).trimEnd());
  if (!m) return null;
  let [, file, ln, col, sev, msg] = m;
  file = file.trim();
  if (/^(In file included from|from)\s/.test(file)) return null;
  const severity = sev === 'fatal error' ? 'error' : sev;
  return { file: relativize(file, projectDir, cwd), line: Number(ln), col: col ? Number(col) : 1, severity, message: msg };
}

function relativize(file, projectDir, cwd) {
  if (!projectDir) return file;
  let real;
  try { real = fs.realpathSync(projectDir); } catch { real = projectDir; }
  const candidates = path.isAbsolute(file)
    ? [file]
    : [path.resolve(projectDir, file), cwd ? path.resolve(cwd, file) : null].filter(Boolean);
  for (const c of candidates) {
    let abs = c;
    try { abs = fs.realpathSync(c); } catch { if (!path.isAbsolute(file)) continue; }
    for (const base of [real, path.resolve(projectDir)]) {
      if (abs.startsWith(base + path.sep)) return abs.slice(base.length + 1).split(path.sep).join('/');
    }
  }
  return file;
}

export function parseDiagnostics(text, opts) {
  const out = [];
  for (const line of text.split(/\r?\n/)) {
    const d = parseDiagnosticLine(line, opts);
    if (d) out.push(d);
  }
  return out;
}

/**
 * Run `node <script> ...args`, streaming lines to onLine(stream, line).
 * Resolves {code, signal, json, diagnostics, stderrTail}. `json` = last stdout line that parses as an object.
 */
export function runScript({ script, args, cwd, env, onLine, projectDir, timeoutMs, registry }) {
  return new Promise((resolve) => {
    const child = spawn(process.execPath, [script, ...args], { cwd, env, stdio: ['ignore', 'pipe', 'pipe'] });
    registry?.add(child);
    let json = null;
    const diagnostics = [];
    const tail = [];
    let timer = null;
    if (timeoutMs) timer = setTimeout(() => { tail.push(`[e32] timed out after ${timeoutMs} ms`); child.kill('SIGKILL'); }, timeoutMs);
    const handle = (stream) => (line) => {
      if (stream === 'stdout' && line.trimStart().startsWith('{')) {
        try { const v = JSON.parse(line); if (v && typeof v === 'object') { json = v; return; } } catch {}
      }
      const d = parseDiagnosticLine(line, { projectDir, cwd });
      if (d) diagnostics.push(d);
      tail.push(stripAnsi(line)); if (tail.length > 40) tail.shift();
      onLine(stream, line);
    };
    let open = 2;
    let exit = null;
    const finish = () => {
      if (open > 0 || !exit) return;
      clearTimeout(timer);
      registry?.delete(child);
      resolve({ ...exit, json, diagnostics, tail });
    };
    lineSplitter(child.stdout, handle('stdout'));
    lineSplitter(child.stderr, handle('stderr'));
    child.stdout.on('close', () => { open--; finish(); });
    child.stderr.on('close', () => { open--; finish(); });
    child.on('error', (e) => { tail.push(String(e.message)); exit = { code: -1, signal: null }; open = 0; finish(); });
    child.on('exit', (code, signal) => { exit = { code, signal }; finish(); });
  });
}

/** Mutex + coalescing per key. schedule(key, sub, run) dedupes requests with the same `sub` that are waiting. */
export class BuildQueue {
  constructor() { this.state = new Map(); }

  _st(key) {
    let st = this.state.get(key);
    if (!st) { st = { busy: false, pending: new Map(), lockChain: Promise.resolve() }; this.state.set(key, st); }
    return st;
  }

  isRunning(key) { return !!this.state.get(key)?.busy; }

  /** Exclusive section for `key` (used by flash). */
  lock(key, fn) {
    const st = this._st(key);
    const p = st.lockChain.then(() => fn());
    st.lockChain = p.catch(() => {});
    return p;
  }

  /**
   * Request a run. If one with the same `sub` is already waiting, join it (and merge opts
   * with `merge`). Runs execute one at a time per key; a request made while a run is in
   * progress becomes (or joins) the single follow-up run.
   */
  schedule(key, sub, opts, run, merge = (a, b) => ({ ...a, ...b })) {
    const st = this._st(key);
    let entry = st.pending.get(sub);
    if (entry) { entry.opts = merge(entry.opts, opts); return entry.promise; }
    entry = { opts };
    entry.promise = new Promise((res, rej) => { entry.resolve = res; entry.reject = rej; });
    st.pending.set(sub, entry);
    this._pump(key, run);
    return entry.promise;
  }

  _pump(key, run) {
    const st = this._st(key);
    if (st.busy || st.pending.size === 0) return;
    const [sub, entry] = st.pending.entries().next().value;
    st.pending.delete(sub);
    st.busy = true;
    this.lock(key, () => run(entry.opts))
      .then(entry.resolve, entry.reject)
      .finally(() => { st.busy = false; this._pump(key, run); });
  }
}

export class Builder {
  constructor({ root, cacheDir, projects, boards, emit, env, scripts }) {
    this.root = root;
    this.cacheDir = cacheDir;
    this.projects = projects;
    this.boards = boards;
    this.emit = emit;
    this.env = env;
    this.scripts = scripts; // {wasm, esp32, linux}
    this.queue = new BuildQueue();
    this.nextId = 1;
    this.children = new Set();
    this.lastGood = new Map(); // `${project}/${board}` -> buildId
  }

  newId() { return String(this.nextId++); }

  wasmOut(project, board) { return path.join(this.cacheDir, 'wasm', project, board); }
  artifactsDir(project, board) { return path.join(this.cacheDir, 'artifacts', project, board); }
  esp32Dir(project, board) { return path.join(this.cacheDir, this.isLinux(board) ? 'linux' : 'esp32', project, board); }

  /** Board profile builds natively for Linux (hal/linux) instead of ESP32. */
  isLinux(board) { try { return this.boards.get(board).target === 'linux'; } catch { return false; } }

  /** The board build script for a profile. */
  boardScript(board) { return this.isLinux(board) ? this.scripts.linux : this.scripts.esp32; }

  /** Build `target` for project; coalesces with a waiting request for the same board. */
  build(target, { project, board, reason = 'api' }) {
    const p = this.projects.get(project);
    board = board || this.projects.boardOf(p.name);
    this.boards.get(board); // throws NOT_FOUND
    const key = `${p.name}\u0000${target}`;
    return this.queue.schedule(key, board, { project: p.name, board, reason },
      (o) => (target === 'wasm' ? this._runWasm(o) : this._runEsp32(o)),
      (a, b) => ({ ...a, reason: a.reason === 'api' || b.reason === 'api' ? 'api' : 'auto' }));
  }

  lockEsp32(project, fn) { return this.queue.lock(`${project}\u0000esp32`, fn); }

  _scriptMissing(target, script, base) {
    const res = { ...base, ok: false, durationMs: 0, diagnostics: [], error: `${target} build script not found: ${script}`, code: 'TOOL_MISSING' };
    this.emit({ type: 'build.done', ...res });
    return res;
  }

  async _runWasm({ project, board, reason }) {
    const buildId = this.newId();
    const base = { buildId, target: 'wasm', project, board };
    this.emit({ type: 'build.start', ...base, reason });
    const script = this.scripts.wasm;
    if (!fs.existsSync(script)) return this._scriptMissing('wasm', script, base);
    const out = this.wasmOut(project, board);
    await fsp.mkdir(out, { recursive: true });
    const projectDir = this.projects.dir(project);
    const t0 = Date.now();
    const r = await runScript({
      script,
      args: ['--project', projectDir, '--board', this.boards.file(board), '--out', out, '--json'],
      cwd: this.root, env: this.env, projectDir, timeoutMs: 5 * 60_000, registry: this.children,
      onLine: (stream, line) => this.emit({ type: 'build.log', buildId, project, target: 'wasm', stream, line }),
    });
    const ok = r.code === 0 && (r.json ? r.json.ok !== false : true) && fs.existsSync(path.join(out, 'app.wasm'));
    const res = { ok, ...base, durationMs: Date.now() - t0, diagnostics: r.diagnostics };
    if (ok) {
      try {
        await this._snapshot(out, this.artifactsDir(project, board), r.json?.outputs);
        this.lastGood.set(`${project}/${board}`, buildId);
        res.wasmUrl = `/artifacts/${project}/${board}/app.wasm?b=${buildId}`;
      } catch (e) {
        res.ok = false;
        res.error = `could not publish artifact: ${e.message}`;
      }
    } else if (!r.diagnostics.some((d) => d.severity === 'error')) {
      res.error = buildError(r, fs.existsSync(path.join(out, 'app.wasm')) || r.code !== 0 ? null : 'app.wasm was not produced');
    }
    this.emit({ type: 'build.done', ...res });
    return res;
  }

  /** Copy the top-level files of `out` (plus listed outputs) into the served artifacts dir. */
  async _snapshot(out, dest, outputs) {
    const tmp = `${dest}.tmp-${process.pid}-${Date.now()}`;
    await fsp.rm(tmp, { recursive: true, force: true });
    await fsp.mkdir(tmp, { recursive: true });
    const files = new Set();
    for (const e of await fsp.readdir(out, { withFileTypes: true })) if (e.isFile()) files.add(e.name);
    if (Array.isArray(outputs)) {
      for (const o of outputs) {
        if (typeof o !== 'string') continue;
        const abs = path.resolve(out, o);
        if (abs.startsWith(path.resolve(out) + path.sep)) files.add(path.relative(out, abs));
      }
    }
    for (const rel of files) {
      const src = path.join(out, rel);
      try { if (!(await fsp.stat(src)).isFile()) continue; } catch { continue; }
      await fsp.mkdir(path.dirname(path.join(tmp, rel)), { recursive: true });
      await fsp.copyFile(src, path.join(tmp, rel));
    }
    await fsp.mkdir(path.dirname(dest), { recursive: true });
    const old = `${dest}.old-${process.pid}-${Date.now()}`;
    try { await fsp.rename(dest, old); } catch {}
    await fsp.rename(tmp, dest);
    await fsp.rm(old, { recursive: true, force: true });
  }

  /** Run the board build script. extra: {upload, port, onLine, flashId} for flashing. */
  async runEsp32Script({ project, board, upload = false, port, onLine }) {
    const script = this.boardScript(board);
    if (!fs.existsSync(script)) return { missing: true, script };
    const dir = this.esp32Dir(project, board);
    await fsp.mkdir(dir, { recursive: true });
    const projectDir = this.projects.dir(project);
    const args = ['--project', projectDir, '--board', this.boards.file(board), '--build-dir', dir];
    if (upload) args.push('--upload', '--port', port);
    args.push('--json');
    return runScript({ script, args, cwd: this.root, env: this.env, projectDir, timeoutMs: 20 * 60_000, registry: this.children, onLine });
  }

  async _runEsp32({ project, board, reason }) {
    const buildId = this.newId();
    const base = { buildId, target: 'esp32', project, board };
    this.emit({ type: 'build.start', ...base, reason });
    const t0 = Date.now();
    const r = await this.runEsp32Script({
      project, board,
      onLine: (stream, line) => this.emit({ type: 'build.log', buildId, project, target: 'esp32', stream, line }),
    });
    if (r.missing) return this._scriptMissing(this.isLinux(board) ? 'linux' : 'esp32', r.script, base);
    const ok = r.code === 0 && (r.json ? r.json.ok !== false : true);
    const res = { ok, ...base, durationMs: Date.now() - t0, diagnostics: r.diagnostics };
    if (r.json && r.json.size && typeof r.json.size === 'object') res.size = r.json.size;
    if (!ok && !r.diagnostics.some((d) => d.severity === 'error')) res.error = buildError(r);
    this.emit({ type: 'build.done', ...res });
    return res;
  }

  close() { for (const c of this.children) try { c.kill('SIGKILL'); } catch {} }
}

export function buildError(r, fallback) {
  if (fallback) return fallback;
  if (r.json && typeof r.json.error === 'string') return r.json.error;
  const last = r.tail.filter((l) => l.trim()).slice(-3).join('\n');
  return `exit ${r.code ?? r.signal}${last ? `: ${last}` : ''}`;
}
