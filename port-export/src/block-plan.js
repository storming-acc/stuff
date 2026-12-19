'use strict';

// The lifter replaces each register read with a (statement, slot) reference
// *before* recording that statement's writes. Within a block all these edges
// therefore point backwards. Use the unique target objects as keys throughout.
function createPlanner({ block, active, references, liveReads, exitRefs, lastWrite }) {
  const { statements } = block;
  const liveOut = new Set();
  for (const index of active) {
    for (const target of statements[index].targets) {
      if (target.reg && block.ve.has(target.reg) && lastWrite(target.reg) === index) liveOut.add(target);
    }
  }

  return function plan(forced) {
    const counts = new Map();
    const host = new Map();
    const materialized = new Set();
    const drop = new Set();
    const conflicts = new Set();
    const nextWrite = new Map();

    function use(refs, index) {
      for (const ref of refs) {
        const target = statements[ref.index].targets[ref.slot];
        const count = counts.get(target) || 0;
        counts.set(target, count + 1);
        if (!count) host.set(target, index);
      }
    }

    // Follow a chain of inlined expressions to the statement that will
    // actually evaluate them. Keep the lifter's conservative depth limit.
    function evaluationPoint(target) {
      for (let depth = 0; depth < 512; depth++) {
        const index = host.get(target);
        if (index === undefined || index === statements.length) return statements.length;
        const { targets } = statements[index];
        if (targets.length !== 1 || !targets[0].reg || materialized.has(targets[0])) return index;
        target = targets[0];
      }
      return statements.length;
    }

    // By the time a definition is reached every surviving use is known. A
    // chain of unused definitions now takes one scan, not one scan per link.
    use(exitRefs, statements.length);
    for (let i = active.length - 1; i >= 0; i--) {
      const index = active[i];
      const { targets, ordered } = statements[index];
      if (!ordered && !targets.some(target => !target.reg || liveOut.has(target) || forced.has(target) || counts.has(target))) {
        drop.add(index);
        continue;
      }
      for (const target of targets) {
        if (!target.reg) continue;
        if (targets.length > 1 || liveOut.has(target) || forced.has(target) || counts.get(target) !== 1) {
          materialized.add(target);
        } else {
          // Moving a read past the next write to its register changes its value.
          const reads = liveReads(index);
          if (reads.size) {
            const end = evaluationPoint(target);
            for (const reg of reads) {
              if (nextWrite.get(reg) < end) conflicts.add(target);
            }
          }
        }
        nextWrite.set(target.reg, index);
      }
      use(references(index), index);
    }
    return { counts, drop, materialized, conflicts };
  };
}

module.exports = { createPlanner };
