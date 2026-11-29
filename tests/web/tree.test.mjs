import test from 'node:test';
import assert from 'node:assert/strict';
import { buildTree, flattenTree, languageFor, isTextFile, isSourceFile, encodePath } from '../../web/lib/tree.js';

const files = [
  { path: 'main.cpp', size: 10 }, { path: 'assets/sprites/hero.bin' }, { path: 'CLAUDE.md' },
  { path: 'assets/a.bin' }, { path: 'Game.h' }, { path: 'src/z.cpp' }, { path: 'src/a.cpp' }, { path: 'main.cpp' },
];

test('builds nested tree, dirs first, case-insensitive, de-duplicated', () => {
  const t = buildTree(files);
  assert.deepEqual(t.children.map((c) => c.name), ['assets', 'src', 'CLAUDE.md', 'Game.h', 'main.cpp']);
  const assets = t.children[0];
  assert.equal(assets.dir, true);
  assert.deepEqual(assets.children.map((c) => c.path), ['assets/sprites', 'assets/a.bin']);
  assert.equal(assets.children[0].children[0].path, 'assets/sprites/hero.bin');
  assert.equal(t.children[4].size, 10);
});

test('flatten honours collapsed dirs', () => {
  const t = buildTree(files);
  const rows = flattenTree(t, new Set(['assets']));
  assert.deepEqual(rows.map((r) => `${r.depth}:${r.node.path}`),
    ['0:assets', '0:src', '1:src/a.cpp', '1:src/z.cpp', '0:CLAUDE.md', '0:Game.h', '0:main.cpp']);
});

test('empty and odd paths', () => {
  assert.deepEqual(buildTree([]).children, []);
  assert.deepEqual(buildTree([{ path: '/x/' }, { path: '' }]).children.map((c) => c.path), ['x']);
});

test('language/text/source helpers and path encoding', () => {
  assert.equal(languageFor('a/b.HPP'), 'cpp');
  assert.equal(languageFor('e32.json'), 'json');
  assert.equal(languageFor('x.bin'), 'plaintext');
  assert.equal(isTextFile('assets/a.bin'), false);
  assert.equal(isTextFile('CLAUDE.md'), true);
  assert.equal(isSourceFile('main.cpp'), true);
  assert.equal(isSourceFile('e32.json'), false);
  assert.equal(encodePath('assets/my file#1.bin'), 'assets/my%20file%231.bin');
});
