// Board profiles (boards/<id>.json), read fresh on each call so edits show up without a restart.
import fs from 'node:fs';
import path from 'node:path';
import { notFound } from './util.mjs';

const ID_RE = /^[a-z0-9][a-z0-9-]{0,31}$/;

export class Boards {
  constructor(dir) { this.dir = dir; }

  ids() {
    let names = [];
    try { names = fs.readdirSync(this.dir); } catch {}
    return names.filter((n) => n.endsWith('.json') && n !== 'schema.json').map((n) => n.slice(0, -5)).filter((id) => ID_RE.test(id)).sort();
  }

  file(id) {
    if (typeof id !== 'string' || !ID_RE.test(id) || id === 'schema') throw notFound(`no such board: ${id}`);
    const f = path.join(this.dir, `${id}.json`);
    if (!fs.existsSync(f)) throw notFound(`no such board: ${id}`);
    return f;
  }

  get(id) { return JSON.parse(fs.readFileSync(this.file(id), 'utf8')); }

  exists(id) { try { this.file(id); return true; } catch { return false; } }

  list() {
    const out = [];
    for (const id of this.ids()) {
      try {
        const b = this.get(id);
        out.push({ id, name: b.name, target: b.target || 'esp32', verified: !!b.verified, display: { width: b.display?.width, height: b.display?.height } });
      } catch (e) {
        console.warn(`[e32] bad board profile ${id}: ${e.message}`);
      }
    }
    return out;
  }

  /** usb_port_glob values from all profiles. */
  portGlobs() {
    const g = new Set();
    for (const id of this.ids()) {
      try { const b = this.get(id); if (typeof b.usb_port_glob === 'string') g.add(b.usb_port_glob); } catch {}
    }
    return [...g];
  }
}
