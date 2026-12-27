'use strict';

const { key, simple } = require('./base');
const flow = require('./flow');
const newvm = require('./newvm');
const { normalize } = require('./name');

// Only rename whole parameter identifiers, never text in strings or comments.
function roles(source) {
  if (!/p\d/.test(source)) return source;
  const tokens = /--|\[\[|["']|[A-Za-z_]\w*/g;
  const parts = [];
  let start = 0;
  let match;
  while ((match = tokens.exec(source))) {
    const token = match[0];
    if (token === '--' || token === '[[') {
      const end = source.indexOf(token === '--' ? '\n' : ']]', tokens.lastIndex);
      if (end < 0) break;
      tokens.lastIndex = end + (token === '--' ? 1 : 2);
    } else if (token === '"' || token === "'") {
      let at = tokens.lastIndex;
      while (at < source.length && source[at] !== token) at += source[at] === '\\' ? 2 : 1;
      tokens.lastIndex = at + 1;
    } else if (/^p\d+$/.test(token)) {
      parts.push(source.slice(start, match.index), 'f');
      start = match.index;
    }
  }
  if (!parts.length) return source;
  parts.push(source.slice(start));
  return parts.join('');
}

function recover(source) {
  const fallback = simple(source);
  // These inputs used to retry the entire pipeline with detection disabled.
  // Detection is only a gate, so don't re-lex a chunk we'll process either way.
  const force = fallback === null || newvm.identify(source);
  let chunk;
  const getChunk = () => (chunk ??= flow.parse(source));
  try {
    const vm = newvm.recover(source, getChunk);
    if (vm && vm.code) return roles(vm.code);
    if (!force && !flow.matches(source, getChunk)) return fallback;
  } catch {
    // A failed VM probe can still fall back to the regular pipeline. A syntax
    // error cannot: both engines use the exact same parser.
    if (!chunk || !force) return force ? source : fallback;
  }
  try {
    return roles(flow.run(getChunk(), { name: 'chunk', x: 2e6 }).source());
  } catch {
    return force ? source : fallback;
  }
}

// Bound both small entries and large fallback outputs in a long-running server.
const MAX_ENTRIES = 32;
const MAX_CHARS = 8_000_000;

class Bridge {
  constructor() {
    this.cache = new Map();
    this.chars = 0;
  }

  async ask(source, options) {
    const id = key(source);
    let entry = this.cache.get(id);
    const previousSize = entry?.size ?? 0;
    if (!entry) {
      const plain = normalize(recover(source));
      entry = { plain, renamed: undefined, size: plain.length };
    }

    let output = entry.plain;
    if (options?.rename === true) {
      output = entry.renamed ?? require('./renamer').renameCode(entry.plain);
      // Toggling Rename or Show ms should not rerun inference. Count distinct
      // bodies against the same LRU budget, never the variable timing comment.
      if (entry.renamed === undefined) {
        const extra = output === entry.plain ? 0 : output.length;
        if (entry.size + extra <= MAX_CHARS) {
          entry.renamed = extra ? output : entry.plain;
          entry.size += extra;
        }
      }
    }

    if (entry.size > MAX_CHARS) return output;
    if (this.cache.delete(id)) this.chars -= previousSize;
    while (this.cache.size >= MAX_ENTRIES || this.chars + entry.size > MAX_CHARS) {
      const oldest = this.cache.keys().next().value;
      this.chars -= this.cache.get(oldest).size;
      this.cache.delete(oldest);
    }
    this.cache.set(id, entry);
    this.chars += entry.size;
    return output;
  }

  close() {
    this.cache.clear();
    this.chars = 0;
  }
}

module.exports = { bridge: Bridge, roles };
