// Snapshot a project's text files and diff two snapshots into added/removed line counts.
import fs from 'node:fs';
import path from 'node:path';

const MAX_FILE_BYTES = 1024 * 1024;
const MAX_FILES = 2000;
const SKIP_DIRS = new Set(['build', 'node_modules']);

/** Map<relPath, string> of every text file in dir (hidden entries, build/ and node_modules/ skipped). */
export function snapshot(dir) {
  const out = new Map();
  const walk = (abs, rel) => {
    let entries;
    try { entries = fs.readdirSync(abs, { withFileTypes: true }); } catch { return; }
    for (const e of entries) {
      if (out.size >= MAX_FILES) return;
      if (e.name.startsWith('.')) continue;
      const a = path.join(abs, e.name);
      const r = rel ? `${rel}/${e.name}` : e.name;
      if (e.isDirectory()) {
        if (!SKIP_DIRS.has(e.name)) walk(a, r);
      } else if (e.isFile()) {
        let buf;
        try {
          if (fs.statSync(a).size > MAX_FILE_BYTES) continue;
          buf = fs.readFileSync(a);
        } catch { continue; }
        if (buf.subarray(0, 8192).includes(0)) continue; // binary
        out.set(r, buf.toString('utf8'));
      }
    }
  };
  walk(dir, '');
  return out;
}

function splitLines(s) {
  if (s === '') return [];
  const lines = s.split('\n');
  if (lines[lines.length - 1] === '') lines.pop();
  return lines;
}

/** {added, removed} line counts between two texts (LCS based; multiset fallback when huge). */
export function lineDiff(a, b) {
  const A = splitLines(a), B = splitLines(b);
  let s = 0;
  while (s < A.length && s < B.length && A[s] === B[s]) s++;
  let ea = A.length, eb = B.length;
  while (ea > s && eb > s && A[ea - 1] === B[eb - 1]) { ea--; eb--; }
  const x = A.slice(s, ea), y = B.slice(s, eb);
  if (!x.length || !y.length) return { added: y.length, removed: x.length };
  let common;
  if (x.length * y.length <= 4_000_000) {
    let prev = new Uint32Array(y.length + 1), cur = new Uint32Array(y.length + 1);
    for (let i = 1; i <= x.length; i++) {
      for (let j = 1; j <= y.length; j++) {
        cur[j] = x[i - 1] === y[j - 1] ? prev[j - 1] + 1 : Math.max(prev[j], cur[j - 1]);
      }
      [prev, cur] = [cur, prev];
    }
    common = prev[y.length];
  } else {
    const counts = new Map();
    for (const l of x) counts.set(l, (counts.get(l) || 0) + 1);
    common = 0;
    for (const l of y) {
      const c = counts.get(l);
      if (c) { common++; counts.set(l, c - 1); }
    }
  }
  return { added: y.length - common, removed: x.length - common };
}

/** [{path, added, removed}] for every file that differs between two snapshots, sorted by path. */
export function diffSnapshots(before, after) {
  const paths = new Set([...before.keys(), ...after.keys()]);
  const out = [];
  for (const p of [...paths].sort()) {
    const a = before.get(p), b = after.get(p);
    if (a === b) continue;
    const d = lineDiff(a ?? '', b ?? '');
    const entry = { path: p, added: d.added, removed: d.removed };
    if (a === undefined) entry.created = true;
    if (b === undefined) entry.deleted = true;
    out.push(entry);
  }
  return out;
}
