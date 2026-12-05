#!/usr/bin/env node
// Builds an E32 app as a standalone ESP32 firmware with arduino-cli (and optionally uploads it).
//
//   node hal/esp32/build_app.mjs --project <dir> --board <boards/x.json | id> --build-dir <dir>
//        [--upload [--port <p>]] [--json] [--define NAME[=VALUE]]... [--clean]
//
// Contract: server/API.md "ESP32 build script". The sketch is generated in <build-dir>/sketch:
//   sketch.ino            from hal/esp32/app_main.ino
//   partitions.csv        the profile's partitions (when it has one)
//   src/e32/              the HAL (hal/esp32/src), e32.h, and e32_board.h generated from the profile
//   src/app/              the project's .c/.cpp/.h/.hpp files (not build/, not hidden)
// arduino-cli builds into <build-dir>/out, so rebuilds are incremental. Files are only rewritten
// when their content changes. Compiler diagnostics go to stderr with paths pointing back to the
// project files (and to hal/ for HAL files). Exit code 0 = success.
// --json: the last stdout line is {"ok", "durationMs", "outputs", "size"?, "port"?, "error"?}.
// Extra -D flags: --define, or the E32_ESP32_EXTRA_FLAGS environment variable (e.g. "-DE32_FPS_LOG").
import { spawn } from 'node:child_process';
import { existsSync, mkdirSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { basename, dirname, isAbsolute, join, relative, resolve, sep } from 'node:path';
import { fileURLToPath } from 'node:url';
import { generateBoardHeader, sanitizeAppName } from './board_header.mjs';

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, '..', '..');
const SRC_EXT = /\.(c|cc|cpp|cxx|h|hh|hpp|hxx|inc|ino)$/i;

export function parseArgs(argv) {
  const o = { defines: [], upload: false, json: false, clean: false };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    const val = () => {
      if (i + 1 >= argv.length) throw new Error(`${a} needs a value`);
      return argv[++i];
    };
    if (a === '--project') o.project = val();
    else if (a === '--board') o.board = val();
    else if (a === '--build-dir') o.buildDir = val();
    else if (a === '--port') o.port = val();
    else if (a === '--upload') o.upload = true;
    else if (a === '--json') o.json = true;
    else if (a === '--clean') o.clean = true;
    else if (a === '--define' || a === '-D') o.defines.push(val());
    else if (a === '--help' || a === '-h') o.help = true;
    else throw new Error(`unknown argument ${a}`);
  }
  return o;
}

export function resolveBoardFile(board, projectDir) {
  let b = board;
  if (!b && projectDir) {
    try { b = JSON.parse(readFileSync(join(projectDir, 'e32.json'), 'utf8')).board; } catch { /* none */ }
  }
  b = b || 'fnk0114s';
  if (b.endsWith('.json') || b.includes('/') || b.includes(sep)) return resolve(b);
  return join(ROOT, 'boards', `${b}.json`);
}

function appNameFor(projectDir) {
  try {
    const j = JSON.parse(readFileSync(join(projectDir, 'e32.json'), 'utf8'));
    if (j && typeof j.name === 'string' && j.name) return sanitizeAppName(j.name);
  } catch { /* no e32.json */ }
  return sanitizeAppName(basename(projectDir));
}

function listSources(dir, base = dir, out = []) {
  for (const e of readdirSync(dir, { withFileTypes: true })) {
    if (e.name.startsWith('.')) continue;
    const p = join(dir, e.name);
    if (e.isDirectory()) {
      if (dir === base && (e.name === 'build' || e.name === 'assets' || e.name === 'node_modules')) continue;
      listSources(p, base, out);
    } else if (e.isFile() && SRC_EXT.test(e.name)) {
      out.push(relative(base, p));
    }
  }
  return out;
}

function listFiles(dir, base = dir, out = []) {
  if (!existsSync(dir)) return out;
  for (const e of readdirSync(dir, { withFileTypes: true })) {
    const p = join(dir, e.name);
    if (e.isDirectory()) listFiles(p, base, out);
    else out.push(relative(base, p));
  }
  return out;
}

function writeIfChanged(file, data) {
  const buf = Buffer.isBuffer(data) ? data : Buffer.from(data);
  try {
    if (readFileSync(file).equals(buf)) return false;
  } catch { /* new file */ }
  mkdirSync(dirname(file), { recursive: true });
  writeFileSync(file, buf);
  return true;
}

/** Mirrors `files` ({relPath: Buffer|string}) into dir: writes changed files, deletes others. */
function mirror(dir, files) {
  for (const [rel, data] of Object.entries(files)) writeIfChanged(join(dir, rel), data);
  for (const rel of listFiles(dir)) if (!(rel in files)) rmSync(join(dir, rel), { force: true });
}

const quote = (s) => (/[\s"']/.test(s) ? `"${s.replace(/"/g, '\\"')}"` : s);

/**
 * Generates the sketch. Returns {sketchDir, outDir, fqbn, profile, props, maps}.
 * maps: [[sketchPrefix, realPrefix]] for turning diagnostic paths back into source paths.
 */
export function prepareSketch({ projectDir, boardFile, buildDir, defines = [], extraFlags = '' }) {
  const profile = JSON.parse(readFileSync(boardFile, 'utf8'));
  if (!profile.arduino_fqbn) throw new Error(`${boardFile}: no arduino_fqbn`);
  const sketchDir = join(buildDir, 'sketch');
  const outDir = join(buildDir, 'out');
  mkdirSync(sketchDir, { recursive: true });

  const sources = listSources(projectDir);
  if (!sources.some((f) => /\.(c|cc|cpp|cxx)$/i.test(f))) throw new Error(`${projectDir}: no .c/.cpp sources`);
  const app = {};
  for (const rel of sources) {
    // .ino files would be merged into the sketch by arduino-cli: compile them as C++ instead.
    const target = rel.replace(/\.ino$/i, '.cpp').split(sep).join('/');
    app[target] = readFileSync(join(projectDir, rel));
  }
  const hal = {};
  for (const f of readdirSync(join(HERE, 'src'))) if (SRC_EXT.test(f)) hal[f] = readFileSync(join(HERE, 'src', f));
  // Renderer, draw API and font shared with the wasm backend (pixel-identical output).
  for (const f of readdirSync(join(ROOT, 'hal', 'common'))) if (SRC_EXT.test(f)) hal[f] = readFileSync(join(ROOT, 'hal', 'common', f));
  hal['e32.h'] = readFileSync(join(ROOT, 'hal', 'include', 'e32.h'));
  hal['e32_board.h'] = generateBoardHeader(profile, { appName: appNameFor(projectDir) });

  writeIfChanged(join(sketchDir, 'sketch.ino'), readFileSync(join(HERE, 'app_main.ino')));
  const partSrc = profile.partitions ? join(dirname(boardFile), profile.partitions) : null;
  if (partSrc) writeIfChanged(join(sketchDir, 'partitions.csv'), readFileSync(partSrc));
  else rmSync(join(sketchDir, 'partitions.csv'), { force: true });
  mirror(join(sketchDir, 'src', 'app'), app);
  mirror(join(sketchDir, 'src', 'e32'), hal);
  // Anything else in the sketch folder is stale (arduino-cli would compile it).
  for (const e of readdirSync(sketchDir)) {
    if (!['sketch.ino', 'partitions.csv', 'bootloader.bin', 'src'].includes(e)) rmSync(join(sketchDir, e), { recursive: true, force: true });
  }
  for (const e of readdirSync(join(sketchDir, 'src'))) {
    if (!['app', 'e32'].includes(e)) rmSync(join(sketchDir, 'src', e), { recursive: true, force: true });
  }

  // The platform makes the bootloader image with esptool on every build (~7 s on macOS, most of
  // it esptool start-up) unless the sketch has a bootloader.bin. It only depends on the FQBN, so
  // the first build's image is reused (see build()); a different FQBN drops it.
  const stamp = join(buildDir, 'bootloader.fqbn');
  let stamped = null;
  try { stamped = readFileSync(stamp, 'utf8'); } catch { /* none */ }
  if (stamped !== profile.arduino_fqbn) {
    rmSync(join(sketchDir, 'bootloader.bin'), { force: true });
    rmSync(stamp, { force: true });
  }

  const inc = `-I${quote(join(sketchDir, 'src', 'e32'))}`;
  const defs = [
    '-DE32_TARGET_ESP32_BUILD=1',
    `-DE32_BOARD_W=${profile.display.width}`,
    `-DE32_BOARD_H=${profile.display.height}`,
    `-DE32_BOARD_FRAMEBUFFER=${profile.hal?.framebuffer ? 1 : 0}`,
    ...defines.map((d) => (d.startsWith('-D') ? d : `-D${d}`)),
    ...(extraFlags ? extraFlags.split(/\s+/).filter(Boolean) : []),
  ];
  const opt = profile.opt_flags || [];
  const bf = profile.build_flags || [];
  const props = {
    'compiler.cpp.extra_flags': [...opt, ...bf, inc, '-std=gnu++17', ...defs].join(' '),
    'compiler.c.extra_flags': [...opt, ...bf, inc, ...defs].join(' '),
    'compiler.c.elf.extra_flags': (profile.link_flags || []).join(' '),
    'compiler.ar.cmd': '{compiler.prefix}gcc-ar',
  };
  const maps = [];
  for (const base of [sketchDir, join(outDir, 'sketch')]) {
    maps.push([join(base, 'src', 'app') + sep, projectDir + sep]);
    maps.push([join(base, 'src', 'e32', 'e32.h'), join(ROOT, 'hal', 'include', 'e32.h')]);
    maps.push([join(base, 'src', 'e32', 'e32_board.h'), join(sketchDir, 'src', 'e32', 'e32_board.h')]);
    maps.push([join(base, 'src', 'e32') + sep, join(HERE, 'src') + sep]);
  }
  return { sketchDir, outDir, fqbn: profile.arduino_fqbn, profile, props, maps };
}

/** Rewrites generated-sketch paths in a compiler output line back to the real source paths. */
export function mapLine(line, maps) {
  if (!maps.length) return line;
  if (!maps.re) {
    const sorted = [...maps].sort((a, b) => b[0].length - a[0].length); // longest match wins
    maps.table = new Map(sorted);
    maps.re = new RegExp(sorted.map(([f]) => f.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')).join('|'), 'g');
  }
  return line.replace(maps.re, (m) => maps.table.get(m)); // one pass: replacements are not re-mapped
}

export function parseSize(text) {
  const f = /Sketch uses (\d+) bytes.*?Maximum is (\d+) bytes/.exec(text);
  const r = /Global variables use (\d+) bytes.*?Maximum is (\d+) bytes/.exec(text);
  if (!f && !r) return null;
  const size = {};
  if (f) { size.flash = Number(f[1]); size.flashMax = Number(f[2]); }
  if (r) { size.ram = Number(r[1]); size.ramMax = Number(r[2]); }
  return size;
}

function run(cmd, args, { maps = [], onStdout } = {}) {
  return new Promise((res) => {
    let child;
    try {
      child = spawn(cmd, args, { stdio: ['ignore', 'pipe', 'pipe'] });
    } catch (e) {
      res({ code: -1, error: e, stdout: '' });
      return;
    }
    let stdout = '';
    const pipe = (stream, write, isOut) => {
      let rest = '';
      stream.setEncoding('utf8');
      stream.on('data', (chunk) => {
        rest += chunk;
        const lines = rest.split('\n');
        rest = lines.pop();
        for (const l of lines) {
          const m = mapLine(l, maps);
          if (isOut) stdout += m + '\n';
          write(m + '\n');
          if (isOut && onStdout) onStdout(m);
        }
      });
      stream.on('end', () => {
        if (rest) {
          const m = mapLine(rest, maps);
          if (isOut) stdout += m;
          write(m + '\n');
        }
      });
    };
    pipe(child.stdout, (s) => process.stderr.write(s), true); // tool chatter: stderr (stdout is for --json)
    pipe(child.stderr, (s) => process.stderr.write(s), false);
    child.on('error', (e) => res({ code: -1, error: e, stdout }));
    child.on('close', (code) => res({ code, stdout }));
  });
}

function globPorts(glob) {
  const g = glob || '/dev/cu.usbserial-*';
  const dir = dirname(g);
  const re = new RegExp('^' + basename(g).replace(/[.+^${}()|[\]\\]/g, '\\$&').replace(/\*/g, '.*').replace(/\?/g, '.') + '$');
  try {
    return readdirSync(dir).filter((f) => re.test(f)).sort().map((f) => join(dir, f));
  } catch {
    return [];
  }
}

export async function build(opts) {
  const t0 = Date.now();
  const projectDir = resolve(opts.project || process.env.INIT_CWD || process.cwd());
  if (!existsSync(projectDir) || !statSync(projectDir).isDirectory()) throw new Error(`project folder not found: ${projectDir}`);
  const boardFile = resolveBoardFile(opts.board, projectDir);
  if (!existsSync(boardFile)) throw new Error(`board profile not found: ${boardFile}`);
  const boardId = basename(boardFile, '.json');
  const buildDir = resolve(opts.buildDir || join(projectDir, 'build', `esp32-${boardId}`));
  if (opts.clean) rmSync(buildDir, { recursive: true, force: true });
  const s = prepareSketch({ projectDir, boardFile, buildDir, defines: opts.defines, extraFlags: process.env.E32_ESP32_EXTRA_FLAGS || '' });
  const cli = process.env.ARDUINO_CLI || 'arduino-cli';
  const args = ['compile', '--no-color', '--fqbn', s.fqbn, '--build-path', s.outDir, '--warnings', 'default'];
  for (const [k, v] of Object.entries(s.props)) args.push('--build-property', `${k}=${v}`);
  args.push(s.sketchDir);
  process.stderr.write(`[esp32] ${boardId}: building ${projectDir} in ${buildDir}\n`);
  const c = await run(cli, args, { maps: s.maps });
  const result = { ok: false, durationMs: 0, outputs: [] };
  if (c.error) {
    result.error = c.error.code === 'ENOENT' ? `${cli} not found` : String(c.error.message || c.error);
    result.code = 'TOOL_MISSING';
  } else if (c.code !== 0) {
    result.error = `arduino-cli compile failed (exit ${c.code})`;
  } else {
    result.ok = true;
    const size = parseSize(c.stdout);
    if (size) result.size = size;
    const boot = join(s.outDir, 'sketch.ino.bootloader.bin');
    if (existsSync(boot) && !existsSync(join(s.sketchDir, 'bootloader.bin'))) {
      writeFileSync(join(s.sketchDir, 'bootloader.bin'), readFileSync(boot));
      writeFileSync(join(buildDir, 'bootloader.fqbn'), s.fqbn);
    }
    for (const f of ['sketch.ino.bin', 'sketch.ino.elf', 'sketch.ino.partitions.bin', 'sketch.ino.bootloader.bin'])
      if (existsSync(join(s.outDir, f))) result.outputs.push(join(s.outDir, f));
  }

  if (result.ok && opts.upload) {
    const port = opts.port || globPorts(s.profile.usb_port_glob)[0];
    if (!port) {
      result.ok = false;
      result.code = 'NO_PORT';
      result.error = `no serial port matching ${s.profile.usb_port_glob || '/dev/cu.usbserial-*'}`;
    } else {
      result.port = port;
      const up = ['upload', '--no-color', '--fqbn', s.fqbn, '-p', port, '--input-dir', s.outDir];
      if (s.profile.upload_speed) up.push('--upload-property', `upload.speed=${s.profile.upload_speed}`);
      up.push(s.sketchDir);
      process.stderr.write(`[esp32] uploading to ${port} at ${s.profile.upload_speed || 'default'} baud\n`);
      const u = await run(cli, up);
      if (u.error || u.code !== 0) {
        result.ok = false;
        result.error = `arduino-cli upload failed (exit ${u.code})`;
      }
    }
  }
  result.durationMs = Date.now() - t0;
  return result;
}

async function main() {
  let opts;
  try {
    opts = parseArgs(process.argv.slice(2));
  } catch (e) {
    process.stderr.write(`build_app: ${e.message}\n`);
    process.exit(2);
  }
  if (opts.help) {
    process.stdout.write('usage: node hal/esp32/build_app.mjs --project <dir> --board <boards/x.json|id> --build-dir <dir> [--upload --port <p>] [--json] [--define NAME[=V]] [--clean]\n');
    return;
  }
  let result;
  try {
    result = await build(opts);
  } catch (e) {
    process.stderr.write(`build_app: ${e.message}\n`);
    result = { ok: false, durationMs: 0, outputs: [], error: e.message };
  }
  if (result.size) {
    const { flash, flashMax, ram, ramMax } = result.size;
    process.stderr.write(`[esp32] flash ${flash}/${flashMax} bytes, static RAM ${ram}/${ramMax} bytes\n`);
  }
  process.stderr.write(`[esp32] ${result.ok ? 'ok' : 'FAILED'} in ${(result.durationMs / 1000).toFixed(1)} s${result.error ? `: ${result.error}` : ''}\n`);
  if (opts.json) process.stdout.write(JSON.stringify(result) + '\n');
  process.exitCode = result.ok ? 0 : 1;
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) main();
