// Projects and their files: lookup across roots, strictly confined paths, CRUD, fs.watch.
import fs from 'node:fs';
import fsp from 'node:fs/promises';
import path from 'node:path';
import { PROJECT_NAME_RE, badRequest, notFound, outside, conflict } from './util.mjs';

export const SOURCE_EXT = new Set(['.c', '.cpp', '.cc', '.h', '.hpp']);
export const isSource = (rel) => SOURCE_EXT.has(path.extname(rel).toLowerCase());

/** Hidden files (any segment starting with '.') and the top-level build/ folder are not listed or watched. */
export function isIgnored(rel) {
  const segs = rel.split('/');
  if (segs[0] === 'build') return true;
  return segs.some((s) => s.startsWith('.'));
}

const isInside = (parent, child) => child === parent || child.startsWith(parent + path.sep);

export const etagOf = (st) => `"${Math.floor(st.mtimeMs)}-${st.size}"`;
export const fileInfo = (rel, st) => ({ path: rel, size: st.size, mtime: Math.floor(st.mtimeMs) });

export class Projects {
  /**
   * @param {{examplesDir:string, projectsDir:string, defaultBoard:()=>string}} opts
   */
  constructor({ examplesDir, projectsDir, defaultBoard }) {
    fs.mkdirSync(projectsDir, { recursive: true });
    const real = (d) => { try { return fs.realpathSync(d); } catch { return path.resolve(d); } };
    // Real paths, so watcher paths and resolved API paths compare equal (macOS /var -> /private/var).
    this.roots = [
      { name: 'examples', dir: real(examplesDir) },
      { name: 'projects', dir: real(projectsDir) },
    ];
    this.defaultBoard = defaultBoard;
  }

  /** {name, root, dir} or null. examples/ wins if a name exists in both. */
  find(name) {
    if (typeof name !== 'string' || !PROJECT_NAME_RE.test(name)) return null;
    for (const r of this.roots) {
      const dir = path.join(r.dir, name);
      try {
        const st = fs.lstatSync(dir);
        if (st.isDirectory()) return { name, root: r.name, dir };
      } catch {}
    }
    return null;
  }

  get(name) {
    if (typeof name !== 'string' || !PROJECT_NAME_RE.test(name)) throw badRequest(`invalid project name: ${name}`);
    const p = this.find(name);
    if (!p) throw notFound(`no such project: ${name}`);
    return p;
  }

  dir(name) { return this.get(name).dir; }

  readMeta(dir) {
    try {
      const m = JSON.parse(fs.readFileSync(path.join(dir, 'e32.json'), 'utf8'));
      return m && typeof m === 'object' ? m : {};
    } catch { return {}; }
  }

  boardOf(name) {
    const p = this.get(name);
    const m = this.readMeta(p.dir);
    return typeof m.board === 'string' && m.board ? m.board : this.defaultBoard();
  }

  list() {
    const seen = new Set();
    const out = [];
    for (const r of this.roots) {
      let names = [];
      try { names = fs.readdirSync(r.dir, { withFileTypes: true }); } catch {}
      for (const d of names) {
        if (!d.isDirectory() || !PROJECT_NAME_RE.test(d.name) || seen.has(d.name)) continue;
        seen.add(d.name);
        const meta = this.readMeta(path.join(r.dir, d.name));
        out.push({ name: d.name, root: r.name, board: typeof meta.board === 'string' && meta.board ? meta.board : this.defaultBoard() });
      }
    }
    return out.sort((a, b) => a.name.localeCompare(b.name));
  }

  /**
   * Resolve a project-relative path. Rejects NUL, absolute paths, backslashes, '..',
   * and anything whose real location (following symlinks) is outside the project.
   * Returns {abs, rel}.
   */
  resolve(name, relRaw) {
    const p = this.get(name);
    if (typeof relRaw !== 'string' || relRaw.length === 0) throw badRequest('empty path');
    if (relRaw.includes('\0')) throw outside('path contains NUL');
    if (relRaw.includes('\\')) throw outside('backslashes are not allowed in paths');
    if (relRaw.startsWith('/') || /^[a-zA-Z]:/.test(relRaw)) throw outside('absolute paths are not allowed');
    const segs = relRaw.split('/').filter((s) => s !== '' && s !== '.');
    if (segs.length === 0) throw badRequest('empty path');
    if (segs.some((s) => s === '..')) throw outside('".." is not allowed in paths');
    const rel = segs.join('/');
    const root = fs.realpathSync(p.dir);
    const abs = path.join(root, ...segs);
    if (!isInside(root, abs) || abs === root) throw outside();
    // Walk every existing component; each must stay inside the project after symlink resolution.
    let cur = root;
    for (const s of segs) {
      cur = path.join(cur, s);
      let st;
      try { st = fs.lstatSync(cur); } catch { break; } // rest does not exist yet
      if (st.isSymbolicLink()) {
        let real;
        try { real = fs.realpathSync(cur); } catch { throw outside('dangling symlink'); }
        if (!isInside(root, real)) throw outside('symlink points outside the project');
      }
    }
    return { abs, rel, project: p };
  }

  async listFiles(name) {
    const p = this.get(name);
    const root = fs.realpathSync(p.dir);
    const out = [];
    const walk = async (dirAbs, relBase) => {
      let ents;
      try { ents = await fsp.readdir(dirAbs, { withFileTypes: true }); } catch { return; }
      for (const e of ents) {
        const rel = relBase ? `${relBase}/${e.name}` : e.name;
        if (isIgnored(rel)) continue;
        const abs = path.join(dirAbs, e.name);
        let st;
        try {
          if (e.isSymbolicLink()) {
            const real = await fsp.realpath(abs);
            if (!isInside(root, real)) continue;
          }
          st = await fsp.stat(abs);
        } catch { continue; }
        if (st.isDirectory()) await walk(abs, rel);
        else if (st.isFile()) out.push(fileInfo(rel, st));
      }
    };
    await walk(root, '');
    return out.sort((a, b) => (a.path < b.path ? -1 : a.path > b.path ? 1 : 0));
  }

  /** Copy project `from` into projects/<name>. */
  async create(name, from) {
    if (typeof name !== 'string' || !PROJECT_NAME_RE.test(name)) throw badRequest('invalid project name (^[a-z0-9][a-z0-9_-]{0,47}$)');
    if (this.find(name)) throw conflict(`project already exists: ${name}`);
    const src = this.get(from);
    const dest = path.join(this.roots[1].dir, name);
    await fsp.cp(src.dir, dest, {
      recursive: true,
      errorOnExist: true,
      force: false,
      verbatimSymlinks: false,
      dereference: true,
      filter: (s) => {
        const rel = path.relative(src.dir, s).split(path.sep).join('/');
        return rel === '' || !isIgnored(rel);
      },
    });
    return { name, root: 'projects', dir: dest };
  }
}

/**
 * Watches the project roots (recursively) and reports changes as
 * onChange({project, path, deleted, mtime}). Changes the server itself made through the
 * API are suppressed via expectWrite()/expectDelete().
 */
export class Watcher {
  constructor(projects, onChange) {
    this.projects = projects;
    this.onChange = onChange;
    this.watchers = [];
    this.pending = new Map(); // abs -> timer
    this.expected = new Map(); // abs -> {until, mtime?, size?, deleted?}
    for (const r of projects.roots) {
      try {
        const w = fs.watch(r.dir, { recursive: true }, (_ev, filename) => {
          if (filename) this._raw(r, filename.toString());
        });
        w.on('error', () => {});
        this.watchers.push(w);
      } catch (e) {
        console.warn(`[e32] cannot watch ${r.dir}: ${e.message}`);
      }
    }
  }

  expectWrite(abs, st) { this.expected.set(abs, { until: Date.now() + 2000, mtime: st.mtimeMs, size: st.size }); }
  expectDelete(abs) { this.expected.set(abs, { until: Date.now() + 2000, deleted: true }); }

  _raw(root, filename) {
    const segs = filename.split(path.sep);
    const project = segs[0];
    const rel = segs.slice(1).join('/');
    if (!rel || isIgnored(rel)) return;
    const p = this.projects.find(project);
    if (!p || p.root !== root.name) return; // shadowed by another root, or not a project
    const abs = path.join(root.dir, ...segs);
    clearTimeout(this.pending.get(abs));
    this.pending.set(abs, setTimeout(() => {
      this.pending.delete(abs);
      this._settle(project, rel, abs);
    }, 60));
  }

  _settle(project, rel, abs) {
    let st = null;
    try { st = fs.statSync(abs); } catch {}
    if (st && st.isDirectory()) return;
    const exp = this.expected.get(abs);
    if (exp) {
      if (Date.now() > exp.until) this.expected.delete(abs);
      else if (exp.deleted ? !st : st && st.mtimeMs === exp.mtime && st.size === exp.size) return;
    }
    const ev = { project, path: rel, source: 'disk' };
    if (st) ev.mtime = Math.floor(st.mtimeMs);
    else ev.deleted = true;
    this.onChange(ev);
  }

  close() {
    for (const w of this.watchers) try { w.close(); } catch {}
    for (const t of this.pending.values()) clearTimeout(t);
    this.watchers = [];
  }
}
