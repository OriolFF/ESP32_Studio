import { test } from 'node:test';
import assert from 'node:assert/strict';
import { start, build } from './helpers.mjs';
import { MemoryFileStore, BUTTONS } from '../../runtime/e32-core.js';

test('input edges, touch, axes, files, stdout, persistence across hot swap, traps', async () => {
  const files = new MemoryFileStore();
  const { core, logs } = await start('io', { files });
  assert.equal(logs[0], "init read=-1 '' has_storage=1 target=1");
  assert.equal(logs[1], 'bad name write=-1');
  assert.equal(logs[2], 'stdout works 42');

  logs.length = 0;
  core.frame(0, { buttons: BUTTONS.A, axes: [300, 0, 0, 0] });
  core.frame(16, { buttons: BUTTONS.A });                 // held: not pressed again
  core.frame(17, { touch: true, tx: 12, ty: 34 });
  assert.deepEqual(logs, [
    `frame dt=0 held=${BUTTONS.A} pressed=${BUTTONS.A} touch=0 -1,-1 ax=300`,
    'write=10 size=10',
    'frame dt=17 held=0 pressed=0 touch=1 12,34 ax=0',
  ]);
  assert.equal(new TextDecoder().decode(files.get('save.bin')), 'hello file');

  // hot swap: a new instance of the app sees the same file store
  logs.length = 0;
  await core.load(await build('io'));
  assert.equal(logs[0], "init read=10 'hello file' has_storage=1 target=1");

  // a trap marks the core crashed
  assert.throws(() => core.frame(16, { buttons: BUTTONS.START }), /app crashed in app_frame/);
  assert.ok(core.crashed);
  assert.throws(() => core.frame(16), /app crashed/);
  // and loading again recovers
  await core.load(await build('io'));
  core.frame(0);
});

test('board without touch / storage: e32_touch false, files -1', async () => {
  const { core, logs } = await start('io', { boardPatch: (b) => { b.touch = null; b.sd = null; } });
  assert.equal(logs[0], "init read=-1 '' has_storage=0 target=1");
  logs.length = 0;
  core.frame(0, { touch: true, tx: 1, ty: 2, buttons: BUTTONS.A });
  assert.deepEqual(logs, [`frame dt=0 held=${BUTTONS.A} pressed=${BUTTONS.A} touch=0 -1,-1 ax=0`, 'write=-1 size=-1']);
});
