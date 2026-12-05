#!/usr/bin/env node
// build_app.mjs - compile an E32 app to a standalone app.wasm for the browser emulator.
//
//   node hal/wasm/build_app.mjs --project <dir> --board <boards/x.json> --out <dir> [--json]
//
// - Compiles every .c/.cpp in the project (skipping build/, hidden dirs, node_modules) with
//   em++/emcc, incrementally: objects + depfiles live in <out>/obj and are reused while the
//   source, its headers and the flags are unchanged.
// - Links the precompiled HAL (hal/wasm/build/libe32.a, rebuilt on demand when its sources or
//   e32.h change) into <out>/app.wasm: a standalone wasm module (no JS glue) whose imports are
//   provided by runtime/e32-core.js. Only app.wasm is written at the top level of <out>.
// - Defines E32_BOARD_W, E32_BOARD_H and E32_TARGET_WASM_BUILD=1.
// - Compiler output (GCC-style diagnostics) goes to stderr. Exit code 0 = success.
// - --json: the last stdout line is {"ok", "durationMs", "outputs", "diagnostics"}.
// - No --project: uses $INIT_CWD (npm run build:wasm from inside a project), else the cwd.
// - No --board: the project's e32.json "board", else fnk0114s. --board also accepts an id.
// - No --out: <project>/build/wasm-<board id>.
//
// Also importable: `import { buildApp, ensureHalLib } from './build_app.mjs'`.

import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import fsp from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));
export const REPO = path.resolve(HERE, '..', '..');
const HAL_SRC = path.join(HERE, 'src');
const HAL_COMMON = path.join(REPO, 'hal', 'common'); // renderer + font shared with hal/esp32
const HAL_DIRS = [HAL_SRC, HAL_COMMON];
const HAL_BUILD = path.join(HERE, 'build');
export const HAL_LIB = path.join(HAL_BUILD, 'libe32.a');
const E32_INCLUDE = path.join(REPO, 'hal', 'include');

const HAL_CFLAGS = ['-O2', '-std=gnu11', '-Wall', '-Wextra', '-Wno-unused-parameter', `-I${E32_INCLUDE}`, `-I${HAL_SRC}`, `-I${HAL_COMMON}`];
const APP_COMMON = ['-O2', '-Wall', '-DE32_TARGET_WASM_BUILD=1', `-I${E32_INCLUDE}`];
const CXX_STD = ['-std=gnu++17'];
const C_STD = ['-std=gnu11'];
const LINK_FLAGS = [
  '-O2', '-sSTANDALONE_WASM=1', '--no-entry', '-sALLOW_MEMORY_GROWTH=1',
  '-sINITIAL_MEMORY=4194304', '-sSTACK_SIZE=65536',
  // make sure the HAL object (exports + malloc wrappers) is always pulled from the archive
  '-Wl,--undefined=e32__frame',
];

const SRC_EXT = new Set(['.c', '.cc', '.cpp', '.cxx']);

// ------------------------------------------------------------------------------------------
// tools

let toolCache = null;
function tools() {
  if (toolCache) return toolCache;
  const find = (name, envVar) => {
    if (process.env[envVar]) return process.env[envVar];
    for (const dir of (process.env.PATH || '').split(path.delimiter)) {
      const p = path.join(dir, name);
      if (dir && fs.existsSync(p)) return p;
    }
    for (const p of [`/opt/homebrew/bin/${name}`, `/usr/local/bin/${name}`]) if (fs.existsSync(p)) return p;
    return null;
  };
  toolCache = { emcc: find('emcc', 'EMCC'), empp: find('em++', 'EMXX'), emar: find('emar', 'EMAR') };
  return toolCache;
}

function run(cmd, args, { cwd, onStderr } = {}) {
  return new Promise((resolve) => {
    const child = spawn(cmd, args, { cwd, stdio: ['ignore', 'pipe', 'pipe'] });
    let out = '', err = '';
    child.stdout.on('data', (d) => { out += d; });
    child.stderr.on('data', (d) => { err += d; });
    child.on('error', (e) => resolve({ code: 127, out, err: err + String(e.message || e) + '\n' }));
    child.on('close', (code) => {
      if (onStderr && err) onStderr(err);
      resolve({ code, out, err });
    });
  });
}

async function pool(items, n, fn) {
  const results = new Array(items.length);
  let next = 0;
  const workers = Array.from({ length: Math.min(n, items.length) }, async () => {
    while (next < items.length) {
      const i = next++;
      results[i] = await fn(items[i], i);
    }
  });
  await Promise.all(workers);
  return results;
}

const mtime = (p) => { try { return fs.statSync(p).mtimeMs; } catch { return -1; } };

// emcc prints cache-generation chatter on stderr; keep it out of diagnostics noise.
const isNoise = (line) => /^(cache|system_libs|shared):INFO:/.test(line);
function cleanStderr(s) {
  return s.split('\n').filter((l) => l && !isNoise(l)).join('\n');
}

// ------------------------------------------------------------------------------------------
// HAL library

/** Build hal/wasm/build/libe32.a if missing or older than its sources. Returns its path. */
export async function ensureHalLib({ log = (s) => process.stderr.write(s) } = {}) {
  const inDirs = (ext) => HAL_DIRS.flatMap((d) => fs.readdirSync(d).filter((f) => f.endsWith(ext)).map((f) => path.join(d, f)));
  const srcs = inDirs('.c');
  const inputs = [
    ...srcs,
    ...inDirs('.h'),
    path.join(E32_INCLUDE, 'e32.h'),
    fileURLToPath(import.meta.url),
  ];
  const stamp = path.join(HAL_BUILD, 'libe32.flags');
  const flagsKey = JSON.stringify(HAL_CFLAGS);
  const libTime = mtime(HAL_LIB);
  const fresh = libTime > 0 && inputs.every((p) => mtime(p) <= libTime) &&
    (() => { try { return fs.readFileSync(stamp, 'utf8') === flagsKey; } catch { return false; } })();
  if (fresh) return HAL_LIB;

  const { emcc, emar } = tools();
  if (!emcc || !emar) throw Object.assign(new Error('emcc/emar not found (brew install emscripten)'), { code: 'TOOL_MISSING' });
  const tag = `${process.pid}-${Date.now()}`;
  const objDir = path.join(HAL_BUILD, `obj-${tag}`);
  await fsp.mkdir(objDir, { recursive: true });
  try {
    const objs = await pool(srcs, os.cpus().length, async (src) => {
      const obj = path.join(objDir, path.basename(src, '.c') + '.o');
      const r = await run(emcc, [...HAL_CFLAGS, '-c', src, '-o', obj]);
      const msg = cleanStderr(r.err);
      if (msg) log(msg + '\n');
      if (r.code !== 0) throw new Error(`HAL compile failed: ${path.relative(REPO, src)}`);
      return obj;
    });
    const tmpLib = path.join(HAL_BUILD, `libe32-${tag}.a`);
    const r = await run(emar, ['rcs', tmpLib, ...objs]);
    if (r.code !== 0) throw new Error(`emar failed: ${r.err}`);
    fs.renameSync(tmpLib, HAL_LIB); // atomic: concurrent builders never see a half-written lib
    fs.writeFileSync(stamp, flagsKey);
  } finally {
    await fsp.rm(objDir, { recursive: true, force: true });
  }
  return HAL_LIB;
}

// ------------------------------------------------------------------------------------------
// app

function listSources(projectDir) {
  const out = [];
  const walk = (rel) => {
    const abs = path.join(projectDir, rel);
    for (const e of fs.readdirSync(abs, { withFileTypes: true })) {
      if (e.name.startsWith('.') || e.name === 'node_modules') continue;
      const r = rel ? `${rel}/${e.name}` : e.name;
      if (e.isDirectory()) {
        if (!rel && e.name === 'build') continue;
        walk(r);
      } else if (e.isFile() && SRC_EXT.has(path.extname(e.name).toLowerCase())) {
        out.push(r);
      }
    }
  };
  walk('');
  return out.sort();
}

/** Parse a make-style depfile into absolute paths of the prerequisites. */
function readDeps(depFile, cwd) {
  let text;
  try { text = fs.readFileSync(depFile, 'utf8'); } catch { return null; }
  const body = text.replace(/\\\r?\n/g, ' ');
  const colon = body.indexOf(': ');
  if (colon < 0) return null;
  const deps = [];
  // split on unescaped spaces
  for (const tok of body.slice(colon + 2).split(/(?<!\\)\s+/)) {
    if (!tok) continue;
    const p = tok.replace(/\\ /g, ' ');
    deps.push(path.isAbsolute(p) ? p : path.join(cwd, p));
  }
  return deps;
}

export function resolveBoard(boardArg, projectDir) {
  let id = boardArg;
  if (!id) {
    try { id = JSON.parse(fs.readFileSync(path.join(projectDir, 'e32.json'), 'utf8')).board; } catch { /* none */ }
  }
  if (!id) id = 'fnk0114s';
  let file = id;
  if (!fs.existsSync(file) || fs.statSync(file).isDirectory()) {
    const cand = path.join(REPO, 'boards', id.endsWith('.json') ? id : `${id}.json`);
    if (fs.existsSync(cand)) file = cand;
  }
  if (!fs.existsSync(file)) throw Object.assign(new Error(`board profile not found: ${boardArg}`), { code: 'NOT_FOUND' });
  const profile = JSON.parse(fs.readFileSync(file, 'utf8'));
  return { file: path.resolve(file), profile };
}

const DIAG_RE = /^(.+?):(\d+):(\d+): (fatal error|error|warning|note): (.*)$/;
const LINK_ERR_RE = /^(?:wasm-ld|em\+\+|emcc): error: (.*)$/;

export function parseDiagnostics(text, projectDir) {
  const diags = [];
  for (const line of text.split('\n')) {
    let m = DIAG_RE.exec(line);
    if (m) {
      let file = m[1];
      const abs = path.resolve(projectDir, file);
      if (abs.startsWith(projectDir + path.sep)) file = path.relative(projectDir, abs).split(path.sep).join('/');
      diags.push({ file, line: +m[2], col: +m[3], severity: m[4] === 'fatal error' ? 'error' : m[4], message: m[5] });
      continue;
    }
    m = LINK_ERR_RE.exec(line);
    if (m) diags.push({ file: '', line: 0, col: 0, severity: 'error', message: m[1] });
  }
  return diags;
}

/**
 * Build a project. Returns {ok, durationMs, outputs, diagnostics, stderr}.
 * opts: {project, board, out, log(stderrText)}
 */
export async function buildApp({ project, board, out, log = (s) => process.stderr.write(s) } = {}) {
  const t0 = performance.now();
  const projectDir = path.resolve(project || process.env.INIT_CWD || process.cwd());
  let stderr = '';
  const emit = (s) => { if (!s) return; stderr += s.endsWith('\n') ? s : s + '\n'; log(s.endsWith('\n') ? s : s + '\n'); };
  const fail = (msg) => {
    if (msg) emit(msg);
    return { ok: false, durationMs: Math.round(performance.now() - t0), outputs: [], diagnostics: parseDiagnostics(stderr, projectDir), stderr };
  };

  if (!fs.existsSync(projectDir) || !fs.statSync(projectDir).isDirectory()) return fail(`e32 build: project folder not found: ${projectDir}`);
  let bd;
  try { bd = resolveBoard(board, projectDir); } catch (e) { return fail(`e32 build: ${e.message}`); }
  const { profile } = bd;
  const W = profile.display?.width, H = profile.display?.height;
  if (!W || !H) return fail(`e32 build: board ${bd.file} has no display.width/height`);
  const outDir = path.resolve(out || path.join(projectDir, 'build', `wasm-${profile.id}`));
  const objDir = path.join(outDir, 'obj');
  await fsp.mkdir(objDir, { recursive: true });

  const { emcc, empp } = tools();
  if (!emcc || !empp) return fail('e32 build: emcc/em++ not found (brew install emscripten)');

  try { await ensureHalLib({ log: emit }); } catch (e) { return fail(`e32 build: ${e.message}`); }

  const sources = listSources(projectDir);
  if (sources.length === 0) return fail(`e32 build: no .c/.cpp files in ${projectDir}`);

  const boardDefs = [`-DE32_BOARD_W=${W}`, `-DE32_BOARD_H=${H}`, `-DE32_BOARD_FRAMEBUFFER=${profile.hal?.framebuffer ? 1 : 0}`, `-I${projectDir}`];
  const flagsFor = (rel) => {
    const isC = path.extname(rel).toLowerCase() === '.c';
    return [...APP_COMMON, ...(isC ? C_STD : CXX_STD), ...boardDefs];
  };
  const flagsHash = (f) => createHash('sha1').update(JSON.stringify(f)).digest('hex').slice(0, 12);

  let compileFailed = false;
  const objs = await pool(sources, Math.max(2, os.cpus().length), async (rel) => {
    const flags = flagsFor(rel);
    const key = rel.replace(/[\\/]/g, '__');
    const obj = path.join(objDir, `${key}.o`);
    const dep = path.join(objDir, `${key}.d`);
    const stampFile = path.join(objDir, `${key}.flags`);
    const hash = flagsHash(flags);
    const objTime = mtime(obj);
    if (objTime > 0) {
      let stamp = '';
      try { stamp = fs.readFileSync(stampFile, 'utf8'); } catch { /* none */ }
      const deps = stamp === hash ? readDeps(dep, projectDir) : null;
      if (deps && deps.every((d) => { const t = mtime(d); return t >= 0 && t <= objTime; })) return obj;
    }
    const isC = path.extname(rel).toLowerCase() === '.c';
    const tmpObj = `${obj}.tmp-${process.pid}`;
    const r = await run(isC ? emcc : empp, [...flags, '-MMD', '-MF', dep, '-MT', obj, '-c', rel, '-o', tmpObj], { cwd: projectDir });
    const msg = cleanStderr(r.err);
    if (msg) emit(msg);
    if (r.code !== 0) {
      compileFailed = true;
      fs.rmSync(tmpObj, { force: true });
      fs.rmSync(obj, { force: true });
      return null;
    }
    fs.renameSync(tmpObj, obj);
    fs.writeFileSync(stampFile, hash);
    return obj;
  });
  if (compileFailed) return fail();

  // drop objects of deleted sources
  const keep = new Set(objs.map((o) => path.basename(o)));
  for (const f of fs.readdirSync(objDir)) {
    if (f.endsWith('.o') && !keep.has(f)) for (const ext of ['.o', '.d', '.flags']) fs.rmSync(path.join(objDir, f.slice(0, -2) + ext), { force: true });
  }

  const wasm = path.join(outDir, 'app.wasm');
  const tmpWasm = path.join(objDir, `app-${process.pid}.wasm`);
  const r = await run(empp, [...objs, HAL_LIB, ...LINK_FLAGS, '-o', tmpWasm], { cwd: projectDir });
  const msg = cleanStderr(r.err);
  if (msg) emit(msg);
  if (r.code !== 0 || !fs.existsSync(tmpWasm)) {
    fs.rmSync(tmpWasm, { force: true });
    return fail(r.code === 0 ? 'e32 build: link produced no app.wasm' : '');
  }
  fs.renameSync(tmpWasm, wasm);
  return { ok: true, durationMs: Math.round(performance.now() - t0), outputs: [wasm], diagnostics: parseDiagnostics(stderr, projectDir), stderr };
}

// ------------------------------------------------------------------------------------------
// CLI

function parseArgs(argv) {
  const a = { json: false };
  for (let i = 0; i < argv.length; i++) {
    const k = argv[i];
    const val = () => { if (i + 1 >= argv.length) throw new Error(`missing value for ${k}`); return argv[++i]; };
    if (k === '--project') a.project = val();
    else if (k === '--board') a.board = val();
    else if (k === '--out') a.out = val();
    else if (k === '--json') a.json = true;
    else if (k === '-h' || k === '--help') a.help = true;
    else if (k.startsWith('--') && k.includes('=')) { const [kk, v] = k.split(/=(.*)/s); argv.splice(i + 1, 0, v); argv[i] = kk; i--; }
    else throw new Error(`unknown argument: ${k}`);
  }
  return a;
}

async function main() {
  let args;
  try { args = parseArgs(process.argv.slice(2)); } catch (e) {
    process.stderr.write(`e32 build: ${e.message}\n`);
    process.exit(2);
  }
  if (args.help) {
    process.stdout.write('usage: node hal/wasm/build_app.mjs --project <dir> --board <boards/x.json|id> --out <dir> [--json]\n');
    return;
  }
  const res = await buildApp(args);
  if (args.json) {
    process.stdout.write(JSON.stringify({ ok: res.ok, durationMs: res.durationMs, outputs: res.outputs, diagnostics: res.diagnostics }) + '\n');
  } else if (res.ok) {
    process.stdout.write(`built ${path.relative(process.cwd(), res.outputs[0]) || res.outputs[0]} in ${res.durationMs} ms\n`);
  }
  process.exitCode = res.ok ? 0 : 1;
}

if (import.meta.url === pathToFileURL(process.argv[1] || '').href) {
  main().catch((e) => { process.stderr.write(`e32 build: ${e.stack || e}\n`); process.exit(1); });
}
