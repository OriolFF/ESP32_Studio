// Build diagnostics (server/API.md "Diagnostics format") -> Monaco markers.

// Monaco's MarkerSeverity values (stable across versions): Hint 1, Info 2, Warning 4, Error 8.
export const MARKER_SEVERITY = { error: 8, warning: 4, note: 2, info: 2 };

/** Normalise paths so "./main.cpp" and "main.cpp" match. */
export function normPath(p) {
  return String(p || '').replace(/\\/g, '/').replace(/^\.\//, '').replace(/\/{2,}/g, '/');
}

/** Group diagnostics by (normalised) file. */
export function groupByFile(diags = []) {
  const out = new Map();
  for (const d of diags || []) {
    if (!d || !d.file) continue;
    const f = normPath(d.file);
    if (!out.has(f)) out.set(f, []);
    out.get(f).push(d);
  }
  return out;
}

/**
 * Map diagnostics for one file to Monaco IMarkerData.
 * getLine(n) -> line text (optional): used to underline the identifier at the column.
 */
export function diagnosticsToMarkers(diags = [], { getLine, lineCount } = {}) {
  return (diags || []).map((d) => {
    let line = Math.max(1, d.line | 0 || 1);
    if (lineCount) line = Math.min(line, Math.max(1, lineCount));
    const col = Math.max(1, d.col | 0 || 1);
    let endCol = col + 1;
    const text = getLine ? getLine(line) : null;
    if (typeof text === 'string') {
      if (!d.col) {
        // No column: underline the whole (trimmed) line.
        const lead = text.length - text.trimStart().length;
        return marker(d, line, lead + 1, Math.max(lead + 2, text.trimEnd().length + 1));
      }
      const rest = text.slice(col - 1);
      const m = /^[A-Za-z_][A-Za-z0-9_]*|^\S/.exec(rest);
      if (m) endCol = col + m[0].length;
    }
    return marker(d, line, col, endCol);
  });
}

function marker(d, line, startColumn, endColumn) {
  return {
    severity: MARKER_SEVERITY[d.severity] ?? MARKER_SEVERITY.error,
    message: String(d.message ?? ''),
    startLineNumber: line, endLineNumber: line, startColumn, endColumn,
    source: 'build',
  };
}

/** Parse one GCC/Clang line `<file>:<line>:<col>: <severity>: <message>`; null if not one. */
export function parseDiagnosticLine(line) {
  const m = /^(.+?):(\d+):(?:(\d+):)?\s*(fatal error|error|warning|note):\s*(.*)$/.exec(String(line).trim());
  if (!m) return null;
  return {
    file: normPath(m[1]), line: +m[2], col: m[3] ? +m[3] : 0,
    severity: m[4] === 'fatal error' ? 'error' : m[4], message: m[5],
  };
}

/** Counts by severity, for the status bar / problems tab. */
export function summarize(diags = []) {
  const s = { error: 0, warning: 0, note: 0 };
  for (const d of diags || []) s[d.severity in s ? d.severity : 'error']++;
  return s;
}
