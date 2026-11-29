// Full arduino-cli builds through hal/esp32/build_app.mjs for the FNK0114S profile (slow: the
// first run compiles the core and libraries, ~1-3 min; later runs reuse the build dirs in
// $TMPDIR/e32-esp32-tests). Nothing is uploaded.
import assert from 'node:assert/strict';
import { execFileSync, spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..', '..');
const script = join(root, 'hal', 'esp32', 'build_app.mjs');
const board = join(root, 'boards', 'fnk0114s.json');
const work = join(tmpdir(), 'e32-esp32-tests');
const TIMEOUT = 20 * 60 * 1000;

let haveCli = true;
try { execFileSync('arduino-cli', ['version'], { stdio: 'ignore' }); } catch { haveCli = false; }

function build(project, name) {
  const r = spawnSync(process.execPath, [script, '--project', project, '--board', board, '--build-dir', join(work, name), '--json'],
    { encoding: 'utf8', timeout: TIMEOUT, maxBuffer: 64 * 1024 * 1024 });
  const lines = r.stdout.trim().split('\n');
  return { code: r.status, json: JSON.parse(lines[lines.length - 1]), stderr: r.stderr };
}

function checkOk(r) {
  assert.equal(r.code, 0, r.stderr.slice(-4000));
  assert.equal(r.json.ok, true);
  assert.ok(r.json.outputs.some((f) => f.endsWith('sketch.ino.bin') && existsSync(f)));
  const s = r.json.size;
  assert.ok(s && s.flash > 100000 && s.flash < s.flashMax, JSON.stringify(s));
  assert.equal(s.flashMax, 0x200000, 'the profile partitions (2 MB app) must be used');
  assert.ok(s.ram > 0 && s.ram < s.ramMax);
}

test('examples/hello builds for the FNK0114S', { skip: !haveCli && 'arduino-cli not installed', timeout: TIMEOUT }, () => {
  const r = build(join(root, 'examples', 'hello'), 'hello');
  checkOk(r);
  console.log(`hello: ${JSON.stringify(r.json.size)} in ${r.json.durationMs} ms`);
});

test('examples/touch_paint builds for the FNK0114S', { skip: !haveCli && 'arduino-cli not installed', timeout: TIMEOUT }, () => {
  const r = build(join(root, 'examples', 'touch_paint'), 'touch_paint');
  checkOk(r);
  console.log(`touch_paint: ${JSON.stringify(r.json.size)} in ${r.json.durationMs} ms`);
});

test('a broken project fails with GCC diagnostics pointing at the project file', { skip: !haveCli && 'arduino-cli not installed', timeout: TIMEOUT }, () => {
  const proj = join(work, 'broken_src');
  rmSync(proj, { recursive: true, force: true });
  mkdirSync(proj, { recursive: true });
  writeFileSync(join(proj, 'main.cpp'), [
    '#include "e32.h"',
    'void app_init(void) {}',
    'void app_frame(uint32_t dt_ms) {',
    '    (void)dt_ms;',
    '    e32_fill_rect(0, 0, 10, 10, no_such_colour);',
    '}', ''].join('\n'));
  const r = build(proj, 'broken');
  assert.notEqual(r.code, 0);
  assert.equal(r.json.ok, false);
  const file = join(proj, 'main.cpp');
  const re = new RegExp(`^(.*main\\.cpp):5:(\\d+): error: .*no_such_colour`, 'm');
  const m = re.exec(r.stderr);
  assert.ok(m, r.stderr.slice(-3000));
  // the path is the project's own file (not the generated sketch copy), so editors can mark it
  assert.ok(m[1] === file || m[1].endsWith(file.replace(/^\/private/, '')), m[1]);
  assert.ok(!r.stderr.includes(join(work, 'broken', 'sketch', 'src', 'app')), 'sketch paths must be mapped back');
});
