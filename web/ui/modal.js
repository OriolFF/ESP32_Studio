// In-page modal dialogs and toasts. Never uses window.alert/confirm/prompt (they block automation).
import { h } from './dom.js';

let openCount = 0;
export const modalOpen = () => openCount > 0;

/**
 * showModal({title, body, actions:[{label, value, kind:'primary'|'danger'}], init(root)})
 * -> Promise<{value, root}>. Escape / backdrop click resolve with value null.
 * An action with validate(root) returning a string keeps the modal open and shows the error.
 */
export function showModal({ title, body, actions = [{ label: 'OK', value: true, kind: 'primary' }], init }) {
  return new Promise((resolve) => {
    const root = document.getElementById('modal-root');
    const errLine = h('p', { class: 'err', hidden: true });
    const content = typeof body === 'string' ? h('div', {}, ...body.split('\n\n').map((p) => h('p', {}, p))) : body;
    const done = (value) => {
      openCount--;
      document.removeEventListener('keydown', onKey, true);
      backdrop.remove();
      prevFocus?.focus?.();
      resolve({ value, root: dialog });
    };
    const buttons = actions.map((a) => h('button', {
      class: a.kind || '', 'data-value': String(a.value),
      onclick: () => {
        const msg = a.validate?.(dialog);
        if (msg) { errLine.textContent = msg; errLine.hidden = false; return; }
        done(a.value);
      },
    }, a.label));
    const dialog = h('div', { class: 'modal', role: 'dialog', 'aria-modal': 'true', 'aria-label': title },
      h('h2', {}, title), h('div', { class: 'body' }, content, errLine), h('div', { class: 'actions' }, buttons));
    const backdrop = h('div', { class: 'modal-backdrop', onmousedown: (e) => { if (e.target === backdrop) done(null); } }, dialog);
    const onKey = (e) => {
      if (e.key === 'Escape') { e.preventDefault(); e.stopPropagation(); done(null); }
      else if (e.key === 'Enter' && e.target.tagName === 'INPUT' && e.target.type === 'text') {
        e.preventDefault();
        const primary = buttons.find((b, i) => actions[i].kind === 'primary') || buttons.at(-1);
        primary?.click();
      }
    };
    const prevFocus = document.activeElement;
    openCount++;
    document.addEventListener('keydown', onKey, true);
    root.append(backdrop);
    init?.(dialog);
    (dialog.querySelector('input[type=text], select') || buttons.find((b, i) => actions[i].kind !== 'danger') || buttons[0])?.focus();
  });
}

export async function confirmModal(title, text, { confirmLabel = 'Confirm', danger = false } = {}) {
  const { value } = await showModal({
    title, body: text,
    actions: [{ label: 'Cancel', value: false }, { label: confirmLabel, value: true, kind: danger ? 'danger' : 'primary' }],
  });
  return value === true;
}

export function toast(text, kind = '', ms = 3500) {
  const el = h('div', { class: `toast ${kind}` }, text);
  document.getElementById('toasts').append(el);
  setTimeout(() => el.remove(), ms);
}
