// Load Monaco from the server's /vendor/monaco/vs (AMD loader; no CDN, no bundler).
let loading = null;

export function loadMonaco(base = '/vendor/monaco/vs') {
  if (loading) return loading;
  loading = new Promise((resolve, reject) => {
    if (window.monaco?.editor) { resolve(window.monaco); return; }
    // Workers: same origin, so a tiny blob that imports Monaco's worker main is enough.
    window.MonacoEnvironment = {
      getWorkerUrl() {
        const origin = location.origin;
        const src = `self.MonacoEnvironment={baseUrl:'${origin}${base.replace(/\/vs$/, '')}/'};importScripts('${origin}${base}/base/worker/workerMain.js');`;
        return URL.createObjectURL(new Blob([src], { type: 'text/javascript' }));
      },
    };
    const s = document.createElement('script');
    s.src = `${base}/loader.js`;
    s.onerror = () => reject(new Error(`could not load ${s.src}`));
    s.onload = () => {
      window.require.config({ paths: { vs: base } });
      window.require(['vs/editor/editor.main'], () => resolve(window.monaco), (err) => reject(err));
    };
    document.head.append(s);
  });
  return loading;
}
