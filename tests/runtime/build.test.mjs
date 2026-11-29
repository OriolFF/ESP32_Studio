import { test } from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { REPO, FIXTURES, TMP } from './helpers.mjs';

const SCRIPT = path.join(REPO, 'hal', 'wasm', 'build_app.mjs');
const cli = (args, opts = {}) => spawnSync(process.execPath, [SCRIPT, ...args], { encoding: 'utf8', ...opts });
const lastJson = (stdout) => JSON.parse(stdout.trim().split('\n').pop());

test('builds examples/hello with --json and rebuilds incrementally fast', () => {
  const out = path.join(TMP, 'cli-hello');
  const args = ['--project', path.join(REPO, 'examples', 'hello'), '--board', path.join(REPO, 'boards', 'fnk0114s.json'), '--out', out, '--json'];
  let r = cli(args);
  assert.equal(r.status, 0, r.stderr);
  const j = lastJson(r.stdout);
  assert.equal(j.ok, true);
  assert.deepEqual(j.outputs, [path.join(out, 'app.wasm')]);
  assert.ok(fs.statSync(j.outputs[0]).size > 1000);
  // only app.wasm at the top level of --out (the server snapshots top-level files)
  assert.deepEqual(fs.readdirSync(out).filter((f) => fs.statSync(path.join(out, f)).isFile()), ['app.wasm']);

  // no-op rebuild
  r = cli(args);
  assert.equal(r.status, 0, r.stderr);
  const noop = lastJson(r.stdout).durationMs;
  // edit-like rebuild: touch main.cpp
  const src = path.join(REPO, 'examples', 'hello', 'main.cpp');
  const now = new Date();
  fs.utimesSync(src, now, now);
  const t0 = performance.now();
  r = cli(args);
  const wall = performance.now() - t0;
  assert.equal(r.status, 0, r.stderr);
  const inc = lastJson(r.stdout).durationMs;
  console.log(`hello: no-op ${noop} ms, recompile+link ${inc} ms (wall incl. node startup ${Math.round(wall)} ms)`);
  assert.ok(inc < 1000, `incremental build took ${inc} ms`);
});

test('compile errors: GCC-style diagnostics on stderr, exit 1, json diagnostics', () => {
  const r = cli(['--project', path.join(FIXTURES, 'syntax_error'), '--board', 'fnk0114s', '--out', path.join(TMP, 'cli-err'), '--json']);
  assert.equal(r.status, 1);
  assert.match(r.stderr, /^main\.cpp:4:13: error: expected expression/m);
  const j = lastJson(r.stdout);
  assert.equal(j.ok, false);
  const d = j.diagnostics.find((x) => x.severity === 'error');
  assert.deepEqual({ file: d.file, line: d.line, col: d.col }, { file: 'main.cpp', line: 4, col: 13 });
  assert.equal(fs.existsSync(path.join(TMP, 'cli-err', 'app.wasm')), false);
});

test('no --project uses $INIT_CWD; --board accepts an id; default --out is <project>/build', () => {
  const proj = path.join(TMP, 'initcwd-proj');
  fs.mkdirSync(proj, { recursive: true });
  fs.writeFileSync(path.join(proj, 'main.c'), '#include "e32.h"\nvoid app_init(void){}\nvoid app_frame(uint32_t dt){(void)dt; e32_clear(E32_BLUE);}\n' +
    '#if E32_BOARD_W != 480 || E32_BOARD_H != 320 || !E32_TARGET_WASM_BUILD\n#error board defines\n#endif\n');
  const r = cli(['--board', 'fnk0114s', '--json'], { env: { ...process.env, INIT_CWD: proj }, cwd: REPO });
  assert.equal(r.status, 0, r.stderr);
  assert.ok(fs.existsSync(path.join(proj, 'build', 'wasm-fnk0114s', 'app.wasm')));
});

test('missing app_frame is a link error', () => {
  const proj = path.join(TMP, 'nolink-proj');
  fs.mkdirSync(proj, { recursive: true });
  fs.writeFileSync(path.join(proj, 'main.cpp'), '#include "e32.h"\nvoid app_init(void){}\n');
  const r = cli(['--project', proj, '--board', 'fnk0114s', '--out', path.join(TMP, 'nolink-out'), '--json']);
  assert.equal(r.status, 1);
  assert.match(r.stderr, /undefined symbol: app_frame/);
});
