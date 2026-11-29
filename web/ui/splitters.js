// Drag handles that resize panes by setting CSS variables on :root. Sizes persist per viewer.
import { store } from './dom.js';

export function initSplitters({ onResize = () => {} } = {}) {
  const rootStyle = document.documentElement.style;
  const saved = store('layout') || {};
  for (const [k, v] of Object.entries(saved)) if (/^--[\w-]+$/.test(k) && typeof v === 'number') rootStyle.setProperty(k, v + 'px');
  for (const sp of document.querySelectorAll('.splitter')) {
    const vertical = sp.classList.contains('v');
    const name = sp.dataset.var, min = +sp.dataset.min || 50, max = +sp.dataset.max || 2000;
    const invert = sp.dataset.invert === '1';
    sp.addEventListener('pointerdown', (e) => {
      e.preventDefault();
      sp.setPointerCapture(e.pointerId);
      const start = vertical ? e.clientX : e.clientY;
      const cur = parseFloat(getComputedStyle(document.documentElement).getPropertyValue(name)) || 200;
      sp.classList.add('dragging');
      document.body.classList.add('resizing');
      const move = (ev) => {
        const d = (vertical ? ev.clientX : ev.clientY) - start;
        const v = Math.round(Math.min(max, Math.max(min, cur + (invert ? -d : d))));
        rootStyle.setProperty(name, v + 'px');
        saved[name] = v;
        onResize();
      };
      const up = () => {
        sp.classList.remove('dragging');
        document.body.classList.remove('resizing');
        sp.removeEventListener('pointermove', move);
        sp.removeEventListener('pointerup', up);
        store('layout', saved);
        onResize();
      };
      sp.addEventListener('pointermove', move);
      sp.addEventListener('pointerup', up);
    });
  }
}
