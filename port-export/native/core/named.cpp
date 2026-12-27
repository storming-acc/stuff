#include "named.hpp"

#include "positions.hpp"
#include "predicates.hpp"
#include "scope.hpp"

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace prometheus {
namespace js {
namespace {

// Every node of the tree in pre-order, the order of src/traversal.js walk().
void preorder(JN& node, std::vector<JN*>& out) {
  out.push_back(&node);
  for_each_child(node, [&](NP& child) { preorder(*child, out); });
}

std::vector<JN*> nodes_of(JN& root) {
  std::vector<JN*> out;
  preorder(root, out);
  return out;
}

// src/flow.js at.q(): where a binding's value becomes visible, by how it was declared.
// Null when the binding has no declaring node.
const char* visibility_mode(const Binding* binding) {
  if (!binding || !binding->declaration) return nullptr;
  switch (binding->declaration->kind) {
    case JK::LocalDeclaration: return "after";
    case JK::LocalFunction: return "from";
    default: return "inside";
  }
}

// src/flow.js at.on(): the binding is visible at the statement `host` (the Positions frames
// decide the order; the reference's label barrier does not apply to Lua 5.1 or Luau).
bool visible_at(const Positions& layout, const Binding* binding, const JN* host) {
  const char* mode = visibility_mode(binding);
  if (!mode) return false;
  const std::string_view how = mode;
  const Frame* e = layout.path(binding->declaration);
  const Frame* f = layout.path(host);
  if (!e || !f || f->depth < e->depth) return false;
  const Frame* g = f;
  while (g->depth > e->depth) g = g->up;
  if (g->up != e->up || g->block != e->block) return false;
  if (how == "after") return g->at > e->at;
  if (how == "from") return g->at >= e->at;
  return g->at == e->at && f->depth > e->depth;
}

// src/flow.js av.carries(): every name used inside `fn` is either declared inside it, global,
// or visible at the host statement.
bool carries(const Positions& layout, JN& fn, const JN* host) {
  std::set<const JN*> inside;
  for (JN* node : nodes_of(fn)) inside.insert(node);
  for (JN* node : nodes_of(fn)) {
    if (node->kind != JK::Name) continue;
    const Binding* binding = node->binding;
    const bool local = binding && binding->kind != Binding::Kind::Global;  // src/flow.js j().c
    if (!local) continue;
    if (!binding->declaration || inside.count(binding->declaration)) continue;
    if (!visible_at(layout, binding, host)) return false;
  }
  return true;
}

// src/flow.js au.Vs(): a block that contains a label. The Lua 5.1 and Luau targets have no
// labels, so no block qualifies.
bool has_label(const JN&) { return false; }

// The unique_ptr slot holding the expression under any parentheses.
NP* unparen_slot(NP& slot) {
  NP* current = &slot;
  while (*current && (*current)->kind == JK::Paren) current = &(*current)->a;
  return current;
}

struct Candidate {
  JN* block;
  JN* host;
  JN* call;
};

// src/flow.js av.fresh(): the first `f<n>` not already used, and marks it used.
std::string fresh(std::set<S>& used) {
  for (int n = 1;; ++n) {
    const std::string candidate = "f" + std::to_string(n);
    const S name(candidate.begin(), candidate.end());
    if (!used.count(name)) {
      used.insert(name);
      return candidate;
    }
  }
}

}  // namespace

std::size_t hoist_named_functions(JN& chunk) {
  const Positions layout(chunk);
  std::vector<Candidate> candidates;
  for (JN* node : nodes_of(chunk)) {
    if (node->kind != JK::Call) continue;
    JN* base = bare(node->a.get());
    if (!base || base->kind != JK::Function) continue;
    const Frame* frame = layout.path(node);
    if (!frame) continue;
    JN* block = const_cast<JN*>(frame->block);  // the tree is owned here; frames only index it
    if (frame->at >= block->list.size()) continue;
    JN* host = block->list[frame->at].get();
    if (!host || has_label(*block)) continue;
    if (!carries(layout, *base, host)) continue;
    candidates.push_back({block, host, node});
  }
  if (candidates.empty()) return 0;

  std::set<S> used = chunk_names(chunk);
  // block -> host statement -> local functions to insert before it, in candidate order.
  std::map<JN*, std::map<JN*, std::vector<NP>>> pending;
  for (const Candidate& candidate : candidates) {
    const std::string name = fresh(used);
    NP& slot = candidate.call->a;
    NP* function_slot = unparen_slot(slot);
    auto declaration = std::make_unique<JN>(JK::LocalFunction);
    declaration->str = S(name.begin(), name.end());
    declaration->a = std::move(*function_slot);  // the literal moves into the local declaration
    pending[candidate.block][candidate.host].push_back(std::move(declaration));
    auto reference = std::make_unique<JN>(JK::Name);
    reference->str = S(name.begin(), name.end());
    slot = std::move(reference);  // the call now names the local function
  }

  std::size_t inserted = 0;
  for (auto& [block, by_host] : pending) {
    std::vector<NP> out;
    for (auto& statement : block->list) {
      const auto found = by_host.find(statement.get());
      if (found != by_host.end()) {
        for (auto& declaration : found->second) {
          out.push_back(std::move(declaration));
          inserted += 1;
        }
      }
      out.push_back(std::move(statement));
    }
    block->list = std::move(out);
  }
  return inserted;
}

}  // namespace js
}  // namespace prometheus
