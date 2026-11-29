import test from 'node:test';
import assert from 'node:assert/strict';
import { shouldLoadBuild, createSaveTimer, buildNum } from '../../web/lib/builds.js';
import { parsePrototypes, parseConstants } from '../../web/lib/e32-header.js';
import { readFileSync } from 'node:fs';

const ok = { target: 'wasm', ok: true, project: 'hello', board: 'fnk0114s', buildId: '17', wasmUrl: '/artifacts/hello/fnk0114s/app.wasm?b=17' };

test('shouldLoadBuild filters target, ok, project, board and order', () => {
  const st = { project: 'hello', board: 'fnk0114s', loadedId: '9' };
  assert.equal(shouldLoadBuild(ok, st), true);
  assert.equal(shouldLoadBuild({ ...ok, buildId: '9' }, st), false);
  assert.equal(shouldLoadBuild({ ...ok, buildId: '10' }, st), true, 'numeric, not string, compare');
  assert.equal(shouldLoadBuild({ ...ok, ok: false }, st), false);
  assert.equal(shouldLoadBuild({ ...ok, wasmUrl: undefined }, st), false);
  assert.equal(shouldLoadBuild({ ...ok, target: 'esp32' }, st), false);
  assert.equal(shouldLoadBuild({ ...ok, project: 'other' }, st), false);
  assert.equal(shouldLoadBuild({ ...ok, board: 'cyd' }, st), false);
  assert.equal(shouldLoadBuild(ok, { ...st, loadedId: null }), true);
  assert.equal(buildNum('x'), -1);
});

test('save timer measures once and expires', () => {
  let t = 1000;
  const timer = createSaveTimer({ now: () => t, maxAgeMs: 5000 });
  assert.equal(timer.take(), null);
  timer.markSave(); t += 300; timer.markSave(); // second save keeps the first start
  t += 400;
  assert.equal(timer.pending(), true);
  assert.equal(timer.take(), 700);
  assert.equal(timer.take(), null);
  timer.markSave(); t += 6000;
  assert.equal(timer.pending(), false);
  assert.equal(timer.take(), null);
});

test('e32.h prototypes parse for completion', () => {
  const src = readFileSync(new URL('../../hal/include/e32.h', import.meta.url), 'utf8');
  const protos = parsePrototypes(src);
  const names = protos.map((p) => p.name);
  for (const n of ['e32_fill_rect', 'e32_draw_text', 'e32_buttons', 'e32_log', 'e32_file_read'])
    assert.ok(names.includes(n), n);
  assert.equal(new Set(names).size, names.length);
  assert.match(protos.find((p) => p.name === 'e32_screen_w').doc, /logical width/);
  const consts = parseConstants(src);
  assert.ok(consts.includes('E32_BTN_A') && consts.includes('E32_WHITE') && !consts.includes('E32_H'));
});
