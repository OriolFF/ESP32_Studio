// Extract function prototypes (and their doc comment) from e32.h for editor completion.

export function parsePrototypes(src) {
  const out = [];
  const seen = new Set();
  const lines = String(src).split('\n');
  let doc = [];
  for (let i = 0; i < lines.length; i++) {
    const raw = lines[i];
    const line = raw.trim();
    if (/^\/\*\*?/.test(line) && !/\*\//.test(line)) {
      doc = [line.replace(/^\/\*\*?\s?/, '')];
      while (++i < lines.length && !/\*\//.test(lines[i])) doc.push(lines[i].trim().replace(/^\*\s?/, ''));
      if (i < lines.length) doc.push(lines[i].trim().replace(/\*\/.*$/, '').replace(/^\*\s?/, ''));
      continue;
    }
    const one = /^\/\*+\s?(.*?)\s*\*\/$/.exec(line);
    if (one) { if (!/^=+$/.test(one[1])) doc = [one[1]]; continue; }
    const m = /^((?:const\s+)?[A-Za-z_][\w\s\*]*?[\s\*])(e32_\w+)\s*\(([^)]*)\)\s*(?:E32_\w+\([^)]*\)\s*)?;\s*(?:\/\*\s*(.*?)\s*\*\/|\/\/\s*(.*))?$/.exec(line);
    if (m && !line.startsWith('#') && !line.startsWith('typedef')) {
      const name = m[2];
      if (!seen.has(name)) {
        seen.add(name);
        const trailing = m[4] || m[5] || '';
        out.push({
          name, returns: m[1].trim(), params: m[3].trim(),
          signature: `${m[1].trim()} ${name}(${m[3].trim()})`,
          doc: (trailing || doc.filter(Boolean).join(' ')).replace(/={4,}/g, '').replace(/\s+/g, ' ').trim(),
        });
      }
      doc = [];
    } else if (line && !line.startsWith('*') && !line.startsWith('//')) {
      doc = [];
    }
  }
  return out;
}

/** Names of #define constants like E32_BTN_A, E32_WHITE. */
export function parseConstants(src) {
  const out = new Set();
  for (const m of String(src).matchAll(/^\s*#define\s+(E32_[A-Z0-9_]+)\b/gm)) out.add(m[1]);
  for (const m of String(src).matchAll(/\b(E32_[A-Z0-9_]+)\s*=/g)) out.add(m[1]);
  return [...out].filter((n) => !/^E32_H$|_H_?$/.test(n)).sort();
}
