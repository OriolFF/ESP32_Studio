// Small shared helpers: HTTP errors, JSON I/O, line splitting, tool lookup.
import fs from 'node:fs';
import path from 'node:path';

export class ApiError extends Error {
  constructor(status, code, message) {
    super(message);
    this.status = status;
    this.code = code;
  }
}

export const badRequest = (msg) => new ApiError(400, 'BAD_REQUEST', msg);
export const notFound = (msg) => new ApiError(404, 'NOT_FOUND', msg);
export const outside = (msg = 'path resolves outside the project') => new ApiError(400, 'PATH_OUTSIDE_PROJECT', msg);
export const conflict = (msg) => new ApiError(409, 'CONFLICT', msg);
export const busy = (msg) => new ApiError(409, 'BUSY', msg);
export const noPort = (msg = 'no serial port found') => new ApiError(400, 'NO_PORT', msg);
export const toolMissing = (msg) => new ApiError(503, 'TOOL_MISSING', msg);
export const failed = (msg) => new ApiError(500, 'FAILED', msg);

export function sendJson(res, status, obj, headers = {}) {
  const body = Buffer.from(JSON.stringify(obj));
  res.writeHead(status, {
    'Content-Type': 'application/json; charset=utf-8',
    'Content-Length': body.length,
    'Cache-Control': 'no-store',
    ...headers,
  });
  res.end(body);
}

export function sendError(res, err) {
  if (res.headersSent) { try { res.end(); } catch {} return; }
  if (err instanceof ApiError) return sendJson(res, err.status, { error: err.message, code: err.code });
  if (err && err.code === 'ENOENT') return sendJson(res, 404, { error: 'not found', code: 'NOT_FOUND' });
  return sendJson(res, 500, { error: String(err && err.message || err), code: 'FAILED' });
}

export function readBody(req, limit = 32 * 1024 * 1024) {
  return new Promise((resolve, reject) => {
    const chunks = [];
    let size = 0;
    req.on('data', (c) => {
      size += c.length;
      if (size > limit) {
        reject(new ApiError(413, 'BAD_REQUEST', 'body too large'));
        req.destroy();
        return;
      }
      chunks.push(c);
    });
    req.on('end', () => resolve(Buffer.concat(chunks)));
    req.on('error', reject);
  });
}

export async function readJson(req) {
  const buf = await readBody(req, 4 * 1024 * 1024);
  if (buf.length === 0) return {};
  try {
    const v = JSON.parse(buf.toString('utf8'));
    if (v === null || typeof v !== 'object' || Array.isArray(v)) throw new Error('not an object');
    return v;
  } catch {
    throw badRequest('body must be a JSON object');
  }
}

/** Calls onLine(line) for each complete line of a stream; flushes the tail on end. */
export function lineSplitter(stream, onLine) {
  let buf = '';
  stream.setEncoding('utf8');
  stream.on('data', (d) => {
    buf += d;
    let i;
    while ((i = buf.indexOf('\n')) >= 0) {
      onLine(buf.slice(0, i).replace(/\r$/, ''));
      buf = buf.slice(i + 1);
    }
  });
  stream.on('end', () => { if (buf.length) onLine(buf.replace(/\r$/, '')); buf = ''; });
}

/** True when an executable called `name` is on PATH. */
export function onPath(name, envPath = process.env.PATH || '') {
  for (const dir of envPath.split(path.delimiter)) {
    if (!dir) continue;
    try { fs.accessSync(path.join(dir, name), fs.constants.X_OK); return true; } catch {}
  }
  return false;
}

/** Minimal glob (only `*` and `?` in the last path segment) -> sorted matching paths. */
export function globSimple(pattern) {
  const dir = path.dirname(pattern);
  const base = path.basename(pattern);
  const re = globToRegExp(base);
  let names;
  try { names = fs.readdirSync(dir); } catch { return []; }
  return names.filter((n) => re.test(n)).map((n) => path.join(dir, n)).sort();
}

export function globToRegExp(glob) {
  const esc = glob.replace(/[.+^${}()|[\]\\]/g, '\\$&').replace(/\*/g, '.*').replace(/\?/g, '.');
  return new RegExp('^' + esc + '$');
}

export const stripAnsi = (s) => s.replace(/\x1b\[[0-9;?]*[ -/]*[@-~]/g, '');

export const PROJECT_NAME_RE = /^[a-z0-9][a-z0-9_-]{0,47}$/;
