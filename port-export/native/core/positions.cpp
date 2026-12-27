#include "positions.hpp"

namespace prometheus {
namespace js {

Positions::Positions(const JN& root) {
  // The chunk itself is not a Block of the reference (it is a Chunk node with a body); its body
  // block is the chunk level, so the root block is visited with no incoming frame.
  visit(root, nullptr);
}

void Positions::visit(const JN& node, const Frame* up) {
  if (node.kind != JK::Block) {
    paths_[&node] = up;
    nodes_.push_back(&node);
    // Expression and statement nodes inherit the frame of the statement that contains them.
    for_each_child(const_cast<JN&>(node), [&](NP& child) { visit(*child, up); });
    return;
  }
  const std::size_t depth = up ? up->depth + 1 : 1;
  for (std::size_t at = 0; at < node.list.size(); ++at) {
    frames_.push_back(Frame{&node, at, up, depth});
    visit(*node.list[at], &frames_.back());
  }
}

const Frame* Positions::path(const JN* node) const {
  const auto found = paths_.find(node);
  return found == paths_.end() ? nullptr : found->second;
}

bool Positions::precedes(const JN* a, const JN* b) const {
  const Frame* c = path(a);
  const Frame* d = path(b);
  if (!c || !d) return false;
  const Frame* e = c;
  const Frame* f = d;
  while (e->depth > f->depth) e = e->up;
  while (f->depth > e->depth) f = f->up;
  if (e == f) return false;
  while (e->up != f->up) {
    e = e->up;
    f = f->up;
  }
  return !(e != c || e->block != f->block || e->at >= f->at);
}

}  // namespace js
}  // namespace prometheus
