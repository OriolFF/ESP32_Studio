import test from 'node:test';
import assert from 'node:assert/strict';
import { diagnosticsToMarkers, groupByFile, parseDiagnosticLine, summarize, normPath, MARKER_SEVERITY }
  from '../../web/lib/diagnostics.js';

const src = ['#include "e32.h"', '', 'void app_frame(uint32_t dt) {', '    e32_fil_rect(0, 0, 1, 1, 0);', '}'];
const getLine = (n) => src[n - 1];

test('maps severity and underlines the identifier at the column', () => {
  const [m] = diagnosticsToMarkers([{ file: 'main.cpp', line: 4, col: 5, severity: 'error', message: "use of undeclared identifier 'e32_fil_rect'" }],
    { getLine, lineCount: src.length });
  assert.deepEqual(m, { severity: MARKER_SEVERITY.error, message: "use of undeclared identifier 'e32_fil_rect'",
    startLineNumber: 4, endLineNumber: 4, startColumn: 5, endColumn: 17, source: 'build' });
});

test('warnings/notes and missing column', () => {
  const ms = diagnosticsToMarkers([
    { file: 'main.cpp', line: 3, col: 0, severity: 'warning', message: 'w' },
    { file: 'main.cpp', line: 4, col: 17, severity: 'note', message: 'n' },
  ], { getLine });
  assert.equal(ms[0].severity, 4);
  assert.equal(ms[0].startColumn, 1);
  assert.equal(ms[0].endColumn, src[2].length + 1);
  assert.equal(ms[1].severity, 2);
  assert.equal(ms[1].endColumn, 18); // "(" single char
});

test('no model text: one char wide; line clamped to the model', () => {
  const [a] = diagnosticsToMarkers([{ line: 3, col: 7, severity: 'error', message: 'x' }]);
  assert.equal(a.startColumn, 7); assert.equal(a.endColumn, 8);
  const [b] = diagnosticsToMarkers([{ line: 99, col: 1, severity: 'bogus', message: 'x' }], { lineCount: 5 });
  assert.equal(b.startLineNumber, 5); assert.equal(b.severity, 8);
  const [c] = diagnosticsToMarkers([{ line: 0, col: -3, message: 'x' }]);
  assert.equal(c.startLineNumber, 1); assert.equal(c.startColumn, 1);
});

test('groupByFile normalises paths and skips fileless entries', () => {
  const g = groupByFile([{ file: './main.cpp', line: 1 }, { file: 'main.cpp', line: 2 }, { file: 'src\\a.h', line: 3 }, { line: 4 }]);
  assert.deepEqual([...g.keys()], ['main.cpp', 'src/a.h']);
  assert.equal(g.get('main.cpp').length, 2);
  assert.equal(normPath('a//b'), 'a/b');
});

test('parses gcc/clang lines', () => {
  assert.deepEqual(parseDiagnosticLine("main.cpp:12:5: error: expected ';' after expression"),
    { file: 'main.cpp', line: 12, col: 5, severity: 'error', message: "expected ';' after expression" });
  assert.deepEqual(parseDiagnosticLine('/abs/x.h:3: fatal error: nope.h: No such file'),
    { file: '/abs/x.h', line: 3, col: 0, severity: 'error', message: 'nope.h: No such file' });
  assert.equal(parseDiagnosticLine('em++ -O2 main.cpp'), null);
  assert.equal(parseDiagnosticLine('1 error generated.'), null);
});

test('summarize', () => {
  assert.deepEqual(summarize([{ severity: 'error' }, { severity: 'warning' }, { severity: 'warning' }, {}]),
    { error: 2, warning: 2, note: 0 });
});
