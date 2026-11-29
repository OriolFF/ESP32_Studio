#!/usr/bin/env node
// serve-demo.mjs - tiny static server for runtime/demo.html, bound to 127.0.0.1 only.
// Builds the project to wasm, watches it, rebuilds on every save and tells the page (SSE) to
// hot-swap the new app.wasm.
//
//   node runtime/serve-demo.mjs [--project examples/hello] [--board fnk0114s] [--port 5179]
//   then open http://127.0.0.1:5179/
//
// Routes: /  -> runtime/demo.html, /runtime/** , /boards/**, /demo/app.wasm, /demo/events (SSE),
//         /demo/info (JSON: project, board, last build).
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { buildApp, resolveBoard, REPO } from '../hal/wasm/build_app.mjs';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const args = Object.fromEntries(
  process.argv.slice(2).reduce((acc, a, i, arr) => (a.startsWith('--') ? [...acc, [a.slice(2), arr[i + 1]]] : acc), []),
);
const projectDir = path.resolve(REPO, args.project || 'examples/hello');
const board = resolveBoard(args.board || 'fnk0114s', projectDir);
const port = Number(args.port || process.env.E32_DEMO_PORT || 5179);
// one output dir per (project, board) so several demo servers can run side by side
const outDir = path.join(HERE, 'build', 'demo', `${path.basename(projectDir)}-${createHash('sha1').update(projectDir).digest('hex').slice(0, 8)}`, board.profile.id);

let last = null;      // last build result
let buildNo = 0;
let building = null;
let again = false;
const clients = new Set();

function broadcast(msg) {
  const data = `data: ${JSON.stringify(msg)}\n\n`;
  for (const res of clients) res.write(data);
}

async function rebuild(changedAt, reason) {
  if (building) { again = true; return building; }
  building = (async () => {
    const r = await buildApp({ project: projectDir, board: board.file, out: outDir, log: (s) => process.stderr.write(s) });
    buildNo++;
    last = { ok: r.ok, build: buildNo, durationMs: r.durationMs, diagnostics: r.diagnostics, changedAt, reason,
      url: r.ok ? `/demo/app.wasm?b=${buildNo}` : null };
    console.log(`[demo] build #${buildNo} ${r.ok ? 'ok' : 'FAILED'} in ${r.durationMs} ms (${reason})`);
    broadcast({ type: 'build', ...last });
  })();
  await building;
  building = null;
  if (again) { again = false; await rebuild(Date.now(), 'change'); }
}

// watch the project (debounced)
let timer = null, firstChange = 0;
fs.watch(projectDir, { recursive: true }, (_ev, file) => {
  if (!file || /(^|[\\/])(build|\.)/.test(file) || !/\.(c|cc|cpp|cxx|h|hpp)$/i.test(file)) return;
  if (!timer) firstChange = Date.now();
  clearTimeout(timer);
  timer = setTimeout(() => { timer = null; rebuild(firstChange, `save ${file}`); }, 30);
});

const TYPES = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8', '.mjs': 'text/javascript; charset=utf-8',
  '.json': 'application/json', '.wasm': 'application/wasm', '.css': 'text/css', '.h': 'text/plain; charset=utf-8' };

function sendFile(res, file) {
  fs.readFile(file, (err, data) => {
    if (err) { res.writeHead(404).end('not found'); return; }
    res.writeHead(200, { 'Content-Type': TYPES[path.extname(file)] || 'application/octet-stream', 'Cache-Control': 'no-store' });
    res.end(data);
  });
}

function confined(root, rel) {
  const p = path.resolve(root, '.' + path.posix.normalize('/' + rel));
  return p.startsWith(root + path.sep) ? p : null;
}

const server = http.createServer((req, res) => {
  const url = new URL(req.url, 'http://127.0.0.1');
  const p = decodeURIComponent(url.pathname);
  if (p === '/' || p === '/demo.html') return sendFile(res, path.join(HERE, 'demo.html'));
  if (p === '/demo/app.wasm') return sendFile(res, path.join(outDir, 'app.wasm'));
  if (p === '/demo/info') {
    res.writeHead(200, { 'Content-Type': 'application/json' });
    return res.end(JSON.stringify({ project: path.relative(REPO, projectDir), board: `/boards/${board.profile.id}.json`, last }));
  }
  if (p === '/demo/events') {
    res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-store', Connection: 'keep-alive' });
    res.write(': hi\n\n');
    clients.add(res);
    req.on('close', () => clients.delete(res));
    return;
  }
  if (p.startsWith('/runtime/')) { const f = confined(HERE, p.slice('/runtime/'.length)); return f ? sendFile(res, f) : res.writeHead(400).end(); }
  if (p.startsWith('/boards/')) { const f = confined(path.join(REPO, 'boards'), p.slice('/boards/'.length)); return f ? sendFile(res, f) : res.writeHead(400).end(); }
  res.writeHead(404).end('not found');
});

await rebuild(Date.now(), 'startup');
server.listen(port, '127.0.0.1', () => {
  console.log(`[demo] ${path.relative(REPO, projectDir)} on ${board.profile.id}: http://127.0.0.1:${port}/  (edit and save to hot-swap)`);
});
