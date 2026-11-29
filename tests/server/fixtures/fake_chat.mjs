// Fake server/chat/index.mjs implementing the "Chat module" seam of server/API.md.
import fs from 'node:fs';
import path from 'node:path';
export function createChat({ root, projectDir, emit }) {
  const runs = new Map();
  let n = 0;
  return {
    start({ project, message, sessionId }) {
      for (const r of runs.values()) if (r.project === project) { const e = new Error('busy'); e.code = 'BUSY'; throw e; }
      const runId = `run${++n}`;
      runs.set(runId, { project });
      projectDir(project);
      emit({ type: 'chat.start', runId, project, message, sessionId });
      emit({ type: 'chat.delta', runId, project, text: `you said: ${message}` });
      return runId;
    },
    stop(runId) {
      if (!runs.has(runId)) return false;
      const { project } = runs.get(runId);
      runs.delete(runId);
      emit({ type: 'chat.done', runId, project, sessionId: 's1', ok: false, stopped: true, filesChanged: [] });
      return true;
    },
    sessions(project) { projectDir(project); return [{ sessionId: 's1', started: 1, updated: 2, lastMessage: 'hi' }]; },
    writeProjectClaudeMd(name) { fs.writeFileSync(path.join(projectDir(name), 'CLAUDE.md'), `# ${name} (fake chat, root ${root})\n`); },
    close() {},
  };
}
