'use strict';

const crypto = require('crypto');

function stripcomments(source) {
  if (!source.includes('--')) return source;
  const parts = [];
  let start = 0;
  let at = 0;
  while (at < source.length) {
    const ch = source[at];
    if (ch === '"' || ch === "'") {
      at += 1;
      while (at < source.length && source[at] !== ch) at += source[at] === '\\' ? 2 : 1;
      at += 1;
    } else if (source.startsWith('[[', at)) {
      const end = source.indexOf(']]', at + 2);
      if (end < 0) break;
      at = end + 2;
    } else if (source.startsWith('--', at)) {
      // Copy only at comment boundaries, not once per character of a large string table.
      if (at > start) {
        parts.push(source.slice(start, at));
        if (source[at - 1] !== '\n') parts.push('\n');
      }
      const block = source.startsWith('[[', at + 2);
      const end = block ? source.indexOf(']]', at + 4) : source.indexOf('\n', at + 2);
      at = end < 0 ? source.length : end + (block ? 2 : 0);
      start = at;
    } else {
      at += 1;
    }
  }
  if (!start) return source;
  parts.push(source.slice(start));
  return parts.join('');
}

function key(source) {
  return crypto.createHash('sha256').update(source).digest('hex');
}

function simple(source) {
  const clean = stripcomments(source).trim();
  if (!clean) return '';
  if (/return\s*\(\s*function/.test(clean)) return null;
  // A dot already includes backslashes. Overlapping escape alternatives backtrack
  // exponentially on a malformed string with no closing quote.
  if (/while\s+|repeat\s+|for\s+/.test(clean) && /["'].{2,}["']/.test(clean)) return null;
  if (clean.length > 160 && /\b(?:string\.char|string\.sub|table\.concat|setmetatable|getmetatable)\b/.test(clean)) return null;
  const rows = clean.split(';').map(item => item.trim()).filter(Boolean);
  return rows.join(';\n') + '\n';
}

module.exports = { stripcomments, key, simple };
