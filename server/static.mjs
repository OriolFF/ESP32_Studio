// Static file serving for the IDE, runtime, header, Monaco, boards and build artifacts.
import fs from 'node:fs';
import path from 'node:path';

export const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.htm': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.cjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.map': 'application/json; charset=utf-8',
  '.wasm': 'application/wasm',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.jpg': 'image/jpeg',
  '.jpeg': 'image/jpeg',
  '.gif': 'image/gif',
  '.ico': 'image/x-icon',
  '.ttf': 'font/ttf',
  '.woff': 'font/woff',
  '.woff2': 'font/woff2',
  '.txt': 'text/plain; charset=utf-8',
  '.md': 'text/markdown; charset=utf-8',
  '.c': 'text/plain; charset=utf-8',
  '.cpp': 'text/plain; charset=utf-8',
  '.cc': 'text/plain; charset=utf-8',
  '.h': 'text/plain; charset=utf-8',
  '.hpp': 'text/plain; charset=utf-8',
  '.csv': 'text/csv; charset=utf-8',
  '.ino': 'text/plain; charset=utf-8',
  '.bin': 'application/octet-stream',
};

export const mimeOf = (p) => MIME[path.extname(p).toLowerCase()] || 'application/octet-stream';

/**
 * Serve `rel` (already URL-decoded, '/'-separated) from `baseDir`, refusing anything that
 * escapes it (including via symlinks). Returns true when it handled the request.
 */
export function serveFrom(req, res, baseDir, rel, { cache = 'no-cache' } = {}) {
  if (rel.includes('\0') || rel.includes('\\')) return false;
  const segs = rel.split('/').filter((s) => s && s !== '.');
  if (segs.some((s) => s === '..')) return false;
  let base;
  try { base = fs.realpathSync(baseDir); } catch { return false; }
  let abs = path.join(base, ...segs);
  let real;
  try { real = fs.realpathSync(abs); } catch { return false; }
  if (real !== base && !real.startsWith(base + path.sep)) return false;
  let st;
  try { st = fs.statSync(real); } catch { return false; }
  if (st.isDirectory()) {
    abs = path.join(real, 'index.html');
    try { st = fs.statSync(abs); real = abs; } catch { return false; }
    if (!st.isFile()) return false;
  }
  if (!st.isFile()) return false;
  const etag = `"${Math.floor(st.mtimeMs)}-${st.size}"`;
  const headers = { 'Content-Type': mimeOf(real), 'Content-Length': st.size, 'Cache-Control': cache, ETag: etag };
  if (req.headers['if-none-match'] === etag) {
    res.writeHead(304, { ETag: etag, 'Cache-Control': cache });
    res.end();
    return true;
  }
  res.writeHead(200, headers);
  if (req.method === 'HEAD') { res.end(); return true; }
  fs.createReadStream(real).on('error', () => res.destroy()).pipe(res);
  return true;
}

export const PLACEHOLDER_HTML = `<!doctype html><meta charset="utf-8"><title>esp32_dev</title>
<body style="font:14px system-ui;padding:2em">
<h1>esp32_dev</h1><p>The server is running, but <code>web/index.html</code> does not exist yet.</p>
<p>API: <a href="/api/health">/api/health</a> · <a href="/api/projects">/api/projects</a> · <a href="/api/boards">/api/boards</a></p>
</body>`;
