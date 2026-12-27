#include "temporaries.hpp"

#include "predicates.hpp"
#include "scope.hpp"
#include "services.hpp"

#include <limits>
#include <memory>
#include <vector>

namespace prometheus {
namespace js {
namespace {


// src/flow.js at.ai: the parent of `target` in the subtree of `root`, or null.
const JN* parent_within(JN& root, const JN* target) {
  const JN* found = nullptr;
  for_each_child(root, [&](NP& child) {
    if (found) return;
    if (child.get() == target) {
      found = &root;
      return;
    }
    found = parent_within(*child, target);
  });
  return found;
}

// `target` is `node` or one of its descendants.
bool subtree_contains(JN& node, const JN* target) {
  if (&node == target) return true;
  bool found = false;
  for_each_child(node, [&](NP& child) {
    if (!found) found = subtree_contains(*child, target);
  });
  return found;
}

// src/flow.js at.al: `target` is reachable from `node` without entering a Block.
bool reachable_outside_blocks(JN& node, const JN* target) {
  if (node.kind == JK::Block) return false;
  if (&node == target) return true;
  bool found = false;
  for_each_child(node, [&](NP& child) {
    if (!found) found = reachable_outside_blocks(*child, target);
  });
  return found;
}

// src/flow.js at.Us: the read is a direct operand (unary, binary, index) or the callee of a call.
bool operand_or_callee(JN& root, const JN* read) {
  const JN* parent = parent_within(root, read);
  if (!parent) return false;
  switch (parent->kind) {
    case JK::Unary: case JK::Binary: case JK::Index:
      return true;
    case JK::Call: case JK::MethodCall:
      return bare(parent->a.get()) == read || parent->a.get() == read;
    default:
      return false;
  }
}

// src/flow.js at.Ks: a local function whose body does not refer to its own name.
bool refers_to_name(JN& root, const S& name) {
  if (root.kind == JK::Name && root.str == name) return true;
  bool found = false;
  for_each_child(root, [&](NP& child) {
    if (!found) found = refers_to_name(*child, name);
  });
  return found;
}

// src/flow.js ah: the index of the next statement that is not an empty `do end`.
std::size_t next_statement(const std::vector<NP>& statements, std::size_t index) {
  for (std::size_t c = index + 1; c < statements.size(); ++c) {
    if (!empty_do(statements[c].get())) return c;
  }
  return std::numeric_limits<std::size_t>::max();
}

// src/flow.js d(): the value can produce several results, so it needs parentheses in a slot that
// takes one value (Call, MethodCall, Vararg).
bool multi_valued(const JN* node) {
  return node && (node->kind == JK::Call || node->kind == JK::MethodCall || node->kind == JK::Vararg);
}

class Temporaries {
 public:
  std::size_t count = 0;

  void visit(JN& node) {
    if (node.kind == JK::Block) {
      for (std::size_t c = 0; c < node.list.size(); ++c) {
        if (step(node, c)) count += 1;
      }
    }
    for_each_child(node, [&](NP& child) { visit(*child); });
  }

 private:
  // Nodes replaced by the rewrite. The binding read lists still point at them, so they stay
  // alive until the pass ends (the reference keeps them as garbage too).
  std::vector<NP> retired;

  // src/flow.js am: try to move the value of the statement at `index` into its single use.
  bool step(JN& block, std::size_t index) {
    auto& statements = block.list;
    JN& statement = *statements[index];
    Binding* binding = nullptr;
    JN* value = nullptr;
    NP* owner = nullptr;
    if (const auto assign = single_assignment(&statement)) {
      binding = assign->target->binding;
      value = assign->value;
      owner = &statement.list2[0];
    } else if (const auto local = single_local(&statement)) {
      binding = local->binding;
      value = local->value;
      owner = &statement.list[0];
    } else if (statement.kind == JK::LocalFunction && statement.binding && statement.a
               && !refers_to_name(*statement.a, statement.str)) {
      binding = statement.binding;
      value = statement.a.get();
      owner = &statement.a;
    } else {
      return false;
    }
    if (!is_local(binding) || is_service_call(bare(value))) return false;
    if (binding->reads.size() != 1) return false;
    JN* read = binding->reads[0];

    const std::size_t next = next_statement(statements, index);
    if (next == std::numeric_limits<std::size_t>::max()) return false;
    JN& later = *statements[next];
    if (later.kind == JK::While || later.kind == JK::Repeat) return false;
    if (later.kind == JK::Assignment) {
      for (const auto& target : later.list) {
        if (subtree_contains(*target, read)) return false;
      }
    }
    if (!reachable_outside_blocks(later, read)) return false;
    if (!quiet_before(later, read)) return false;
    const JN* bare_value = bare(value);
    if (bare_value && (bare_value->kind == JK::Table || bare_value->kind == JK::Function)
        && operand_or_callee(later, read)) {
      return false;
    }

    // Move the value out, parenthesised when it is multi-valued, into the read's slot.
    NP moved = std::move(*owner);
    if (multi_valued(bare(moved.get()))) {
      auto paren = std::make_unique<JN>(JK::Paren);
      paren->a = std::move(moved);
      moved = std::move(paren);
    }
    auto replace = [&](NP& slot) {
      if (slot.get() != read) return;
      retired.push_back(std::move(slot));
      slot = std::move(moved);
    };
    for_each_child(later, [&](NP& child) { transform(child, replace); });

    retired.push_back(std::move(statements[index]));
    auto empty = std::make_unique<JN>(JK::Do);
    empty->a = std::make_unique<JN>(JK::Block);
    statements[index] = std::move(empty);
    return true;
  }
};

}  // namespace

std::size_t temporaries(JN& chunk) {
  Temporaries pass;
  pass.visit(chunk);
  return pass.count;
}

}  // namespace js
}  // namespace prometheus
