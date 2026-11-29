// Flat file list ([{path,size,mtime}]) -> nested tree (dirs first, then names, case-insensitive).

export function buildTree(files = []) {
  const root = { name: '', path: '', dir: true, children: [] };
  const dirs = new Map([['', root]]);
  const ensureDir = (path) => {
    if (dirs.has(path)) return dirs.get(path);
    const i = path.lastIndexOf('/');
    const parent = ensureDir(i < 0 ? '' : path.slice(0, i));
    const node = { name: path.slice(i + 1), path, dir: true, children: [] };
    parent.children.push(node);
    dirs.set(path, node);
    return node;
  };
  for (const f of files) {
    const path = String(f.path || '').replace(/^\/+|\/+$/g, '');
    if (!path) continue;
    const i = path.lastIndexOf('/');
    const parent = ensureDir(i < 0 ? '' : path.slice(0, i));
    if (parent.children.some((c) => !c.dir && c.path === path)) continue;
    parent.children.push({ name: path.slice(i + 1), path, dir: false, size: f.size, mtime: f.mtime });
  }
  sortTree(root);
  return root;
}

function sortTree(node) {
  node.children.sort((a, b) => (a.dir !== b.dir ? (a.dir ? -1 : 1)
    : a.name.localeCompare(b.name, undefined, { sensitivity: 'base', numeric: true })));
  for (const c of node.children) if (c.dir) sortTree(c);
}

/** Depth-first list of visible rows given a set of collapsed dir paths. */
export function flattenTree(root, collapsed = new Set(), depth = 0, out = []) {
  for (const c of root.children) {
    out.push({ node: c, depth });
    if (c.dir && !collapsed.has(c.path)) flattenTree(c, collapsed, depth + 1, out);
  }
  return out;
}

const LANGS = { c: 'cpp', cpp: 'cpp', cc: 'cpp', cxx: 'cpp', h: 'cpp', hpp: 'cpp', hh: 'cpp', ino: 'cpp',
  md: 'markdown', json: 'json', js: 'javascript', mjs: 'javascript', txt: 'plaintext', py: 'python',
  sh: 'shell', html: 'html', css: 'css', csv: 'plaintext', ini: 'ini', yml: 'yaml', yaml: 'yaml' };

export function languageFor(path) {
  const ext = String(path).toLowerCase().split('.').pop();
  return LANGS[ext] || 'plaintext';
}

/** Files the editor should open as text (everything else, e.g. assets/*.bin, is binary). */
export function isTextFile(path) {
  const ext = String(path).toLowerCase().split('.').pop();
  return ext in LANGS || !String(path).includes('.') || /^(gitignore|editorconfig)$/.test(ext);
}

export function isSourceFile(path) {
  return /\.(c|cpp|cc|cxx|h|hpp|hh)$/i.test(String(path));
}

/** Encode a project-relative path for /api/projects/:p/files/<path>. */
export function encodePath(path) {
  return String(path).split('/').filter(Boolean).map(encodeURIComponent).join('/');
}
