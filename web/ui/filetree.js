// File tree view: renders buildTree() output, click to open, shows dirty dots and problem badges.
import { h, store } from './dom.js';
import { buildTree, flattenTree, isTextFile } from '../lib/tree.js';

export function createFileTree(el, { onOpen }) {
  let files = [], tree = buildTree([]), active = null, project = '';
  let collapsed = new Set();
  let problems = new Map(); // path -> {error, warning}
  let dirty = new Set();

  const render = () => {
    el.replaceChildren();
    if (!files.length) { el.append(h('div', { class: 'placeholder' }, project ? 'No files' : 'No project')); return; }
    for (const { node, depth } of flattenTree(tree, collapsed)) {
      const p = problems.get(node.path);
      const row = h('div', {
        class: `tree-row${node.path === active ? ' active' : ''}${!node.dir && !isTextFile(node.path) ? ' binary' : ''}`,
        role: 'treeitem', title: node.path, style: `padding-left:${8 + depth * 12}px`, 'data-path': node.path,
        onclick: () => {
          if (node.dir) {
            collapsed.has(node.path) ? collapsed.delete(node.path) : collapsed.add(node.path);
            store('collapsed.' + project, [...collapsed]);
            render();
          } else onOpen(node.path);
        },
      },
      h('span', { class: 'tw' }, node.dir ? (collapsed.has(node.path) ? '▶' : '▼') : ''),
      h('span', { class: 'name' }, node.name + (node.dir ? '/' : '')),
      dirty.has(node.path) ? h('span', { class: 'dot', title: 'unsaved' }, '●') : null,
      p && (p.error || p.warning) ? h('span', { class: `badge ${p.error ? 'err' : 'warn'}`, title: `${p.error} errors, ${p.warning} warnings` },
        String(p.error || p.warning)) : null);
      el.append(row);
    }
  };

  return {
    setFiles(proj, list) {
      if (proj !== project) { project = proj; collapsed = new Set(store('collapsed.' + proj) || []); }
      files = list || [];
      tree = buildTree(files);
      render();
    },
    get files() { return files; },
    setActive(path) { active = path; render(); },
    setProblems(map) { problems = map; render(); },
    setDirty(set) { dirty = new Set(set); render(); },
  };
}
