#pragma once

// Port of src/flow.js module `x` (class Positions) over the framed walk of src/traversal.js.
// Each non-block node gets the statement frame it sits in: the innermost enclosing block, the
// index of the statement in that block, the frame of that block's own position, and its depth.
// precedes(a, b) answers whether a runs before b in the same block, without crossing a nesting
// level. The reference also treats labels as barriers; the native AST has no labels, so that
// check is absent here.

#include "js_ast.hpp"

#include <cstddef>
#include <deque>
#include <map>
#include <vector>

namespace prometheus {
namespace js {

struct Frame {
  const JN* block = nullptr;  // the enclosing Block
  std::size_t at = 0;         // index of the statement in `block`
  const Frame* up = nullptr;  // frame of `block` itself (null at the chunk level)
  std::size_t depth = 0;      // nesting depth of `block` (chunk level is 1)
};

class Positions {
 public:
  // The root is the chunk block. Blocks themselves have no path.
  explicit Positions(const JN& root);

  // Frame of a node, or null when the node is unknown or sits at the chunk level.
  const Frame* path(const JN* node) const;
  bool precedes(const JN* a, const JN* b) const;

  // Every recorded (non-block) node, in framed-walk order.
  const std::vector<const JN*>& nodes() const { return nodes_; }

 private:
  void visit(const JN& node, const Frame* up);

  std::deque<Frame> frames_;  // stable addresses for the Frame pointers
  std::map<const JN*, const Frame*> paths_;
  std::vector<const JN*> nodes_;
};

}  // namespace js
}  // namespace prometheus
