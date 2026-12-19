'use strict';

// Only syntax edges are traversable. Once scopes are resolved, properties such
// as binding and scope point back into the tree.
const CHILDREN = {
  Chunk: { body: 'node' },
  Block: { statements: 'list' },
  LocalDeclaration: { expressions: 'list' },
  LocalFunction: { body: 'node' },
  FunctionDeclaration: { target: 'node', body: 'node' },
  Assignment: { targets: 'list', expressions: 'list' },
  CallStatement: { expression: 'node' },
  Return: { expressions: 'list' },
  Break: {}, Continue: {}, Goto: {}, Label: {},
  Do: { body: 'node' },
  While: { condition: 'node', body: 'node' },
  Repeat: { body: 'node', condition: 'node' },
  If: { condition: 'node', body: 'node', s: 'clauses', e: 'node' },
  NumericFor: { start: 'node', limit: 'node', step: 'node', body: 'node' },
  GenericFor: { expressions: 'list', body: 'node' },
  Nil: {}, True: {}, False: {}, Number: {}, String: {}, Vararg: {}, Name: {},
  Function: { body: 'node' },
  Table: { entries: 'entries' },
  Binary: { lhs: 'node', rhs: 'node' },
  Unary: { argument: 'node' },
  Index: { base: 'node', index: 'node' },
  Call: { base: 'node', args: 'list' },
  MethodCall: { base: 'node', args: 'list' },
  Paren: { expression: 'node' },
};

const fields = Object.create(null);
for (const kind of Object.keys(CHILDREN)) fields[kind] = Object.entries(CHILDREN[kind]);
const empty = [];

// Visit children in source order without allocating an edge object per child.
// Table entries and elseif clauses own their child fields but aren't nodes.
function forEachChild(node, visit, state) {
  const layout = fields[node.kind];
  if (!layout) return;
  for (let i = 0; i < layout.length; i++) {
    const key = layout[i][0];
    const value = node[key];
    if (value == null) continue;
    switch (layout[i][1]) {
      case 'node':
        visit(value, state, node, key, null);
        break;
      case 'list':
        for (let j = 0; j < value.length; j++) visit(value[j], state, node, key, j);
        break;
      case 'clauses':
        for (const clause of value) {
          visit(clause.condition, state, clause, 'condition', null);
          visit(clause.body, state, clause, 'body', null);
        }
        break;
      case 'entries':
        for (const entry of value) {
          if (entry.key) visit(entry.key, state, entry, 'key', null);
          visit(entry.value, state, entry, 'value', null);
        }
    }
  }
}

function addEdge(node, edges, parent, key, index) {
  edges.push({ parent, key, index, node });
}

// Some editing passes need a snapshot of the original edges.
function children(node) {
  if (!node || !fields[node.kind]?.length) return empty;
  const edges = [];
  forEachChild(node, addEdge, edges);
  return edges;
}

function pushList(list, stack, top) {
  if (!list) return top;
  for (let i = list.length - 1; i >= 0; i--) stack[top++] = list[i];
  return top;
}

// The many enter-only passes share this iterative DFS. Push in reverse order
// and access the most common expression shapes directly in the hot loop.
function pushChildren(node, stack, top) {
  switch (node.kind) {
    case 'Name': case 'Number': case 'String': case 'Nil': case 'True': case 'False': case 'Vararg':
      return top;
    case 'Binary':
      stack[top++] = node.rhs;
      stack[top++] = node.lhs;
      return top;
    case 'Index':
      stack[top++] = node.index;
      stack[top++] = node.base;
      return top;
    case 'Call': case 'MethodCall':
      top = pushList(node.args, stack, top);
      stack[top++] = node.base;
      return top;
    case 'Assignment':
      top = pushList(node.expressions, stack, top);
      return pushList(node.targets, stack, top);
    case 'LocalDeclaration': case 'Return':
      return pushList(node.expressions, stack, top);
    case 'Block':
      return pushList(node.statements, stack, top);
  }
  const layout = fields[node.kind];
  if (!layout) return top;
  for (let i = layout.length - 1; i >= 0; i--) {
    const value = node[layout[i][0]];
    if (value == null) continue;
    switch (layout[i][1]) {
      case 'node':
        stack[top++] = value;
        break;
      case 'list':
        top = pushList(value, stack, top);
        break;
      case 'clauses':
        for (let j = value.length - 1; j >= 0; j--) {
          stack[top++] = value[j].body;
          stack[top++] = value[j].condition;
        }
        break;
      case 'entries':
        for (let j = value.length - 1; j >= 0; j--) {
          stack[top++] = value[j].value;
          if (value[j].key) stack[top++] = value[j].key;
        }
    }
  }
  return top;
}

// Keep the pending siblings at each depth on the heap. Deep arithmetic
// expressions would otherwise exhaust the JS call stack before folding.
function queueChild(node, level, parent, key, index) {
  if (!node || !node.kind) return;
  const slot = level.size++;
  const edge = level.edges[slot];
  // Only reuse slots for transforms and visitors that never retain an edge.
  if (!edge || !level.reuse) level.edges[slot] = { node, parent, key, index };
  else {
    edge.node = node;
    edge.parent = parent;
    edge.key = key;
    edge.index = index;
  }
}

function walkWithEdges(root, visitor, replace) {
  if (!root || !root.kind) return root;
  const reuse = !!replace || visitor.reuseEdges === true;
  const path = [{ edges: [{ node: root }], owner: null, size: 1, at: 0, entered: false }];
  let depth = 0;
  while (depth >= 0) {
    const level = path[depth];
    const edge = level.edges[level.at];
    const node = edge.node;
    if (!level.entered) {
      if (visitor?.enter && visitor.enter(node, depth ? edge : null, level.owner) === false) {
        if (++level.at === level.size) depth--;
        continue;
      }
      if (fields[node.kind]?.length) {
        const next = path[depth + 1] ??= { edges: [], reuse, entered: false };
        // The owner is a syntax node even when the actual parent is a table
        // entry or elseif clause without a kind of its own.
        next.owner = node;
        next.at = next.size = 0;
        forEachChild(node, queueChild, next);
        if (next.size) {
          level.entered = true;
          depth++;
          continue;
        }
      }
    }
    if (replace) {
      const result = replace(node);
      if (result !== undefined && result !== node) {
        if (!depth) return result;
        if (edge.index === null) edge.parent[edge.key] = result;
        else edge.parent[edge.key][edge.index] = result;
      }
    } else if (visitor.leave) visitor.leave(node, depth ? edge : null, level.owner);
    level.entered = false;
    if (++level.at === level.size) depth--;
  }
  return root;
}

const EXIT = Symbol('leave');
function walkWithLeave(root, visitor) {
  const stack = [root];
  let top = 1;
  while (top) {
    const node = stack[--top];
    if (node === EXIT) {
      visitor.leave(stack[--top]);
      continue;
    }
    if (!node || !node.kind || (visitor.enter && visitor.enter(node) === false)) continue;
    stack[top++] = node;
    stack[top++] = EXIT;
    top = pushChildren(node, stack, top);
  }
}

function walk(root, visitor) {
  const { enter, leave } = visitor;
  if (enter?.length > 1 || leave?.length > 1) {
    walkWithEdges(root, visitor);
    return;
  }
  if (leave) return walkWithLeave(root, visitor);
  if (!enter) return;
  const stack = [root];
  let top = 1;
  while (top) {
    const node = stack[--top];
    if (node && node.kind && enter(node) !== false) top = pushChildren(node, stack, top);
  }
}

function framed(root, visit) {
  const stack = [root];
  const frames = [null];
  let top = 1;
  while (top) {
    const node = stack[--top];
    if (!node || !node.kind) continue;
    const up = frames[top];
    visit(node, up);
    if (node.kind === 'Block') {
      const depth = up ? up.depth + 1 : 1;
      const statements = node.statements || empty;
      for (let at = statements.length - 1; at >= 0; at--) {
        stack[top] = statements[at];
        frames[top++] = { block: node, at, up, depth };
      }
    } else {
      const start = top;
      top = pushChildren(node, stack, top);
      for (let i = start; i < top; i++) frames[i] = up;
    }
  }
}

function transform(root, replace) {
  return walkWithEdges(root, null, replace);
}

function collect(root, test) {
  const result = [];
  walk(root, { enter(node) { if (test(node)) result.push(node); } });
  return result;
}

module.exports = { CHILDREN, children, forEachChild, pushList, pushChildren, framed, walk, transform, collect };
