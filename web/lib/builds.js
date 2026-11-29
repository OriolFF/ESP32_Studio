// Which build.done events the IDE should act on, and the save -> frame timer.

export function buildNum(id) {
  const n = Number(id);
  return Number.isFinite(n) ? n : -1;
}

/** True when the build is a good wasm build for this project/board and newer than `loadedId`. */
export function shouldLoadBuild(evt, { project, board, loadedId }) {
  if (!evt || evt.target !== 'wasm' || !evt.ok || !evt.wasmUrl) return false;
  if (evt.project !== project) return false;
  if (board && evt.board && evt.board !== board) return false;
  return loadedId == null || buildNum(evt.buildId) > buildNum(loadedId);
}

/**
 * Save -> frame timer. markSave() when a source file save starts; take() when a new build's
 * first frame is on screen returns elapsed ms (or null if no save is pending).
 * Pending saves expire after `maxAgeMs` so an unrelated later build is not attributed.
 */
export function createSaveTimer({ now = () => performance.now(), maxAgeMs = 30000 } = {}) {
  let t0 = null;
  return {
    markSave() { if (t0 == null) t0 = now(); },
    cancel() { t0 = null; },
    pending() { return t0 != null && now() - t0 <= maxAgeMs; },
    take() {
      if (t0 == null) return null;
      const dt = now() - t0;
      t0 = null;
      return dt <= maxAgeMs ? dt : null;
    },
  };
}
