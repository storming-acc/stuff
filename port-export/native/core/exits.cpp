#include "exits.hpp"

#include <optional>
#include <vector>

namespace prometheus {
namespace js {
namespace {

// Pre-order walk: `enter` may rewrite the node's own slots, then the (possibly new) children are
// visited, as in src/traversal.js walk().
template <class F>
void preorder(JN& node, F& enter) {
  enter(node);
  for_each_child(node, [&](NP& child) { preorder(*child, enter); });
}

bool is_exit(const JN* statement) {
  return statement && (statement->kind == JK::Return || statement->kind == JK::Break ||
                       statement->kind == JK::Continue);
}

// src/flow.js `t`: the block ends with Return, Break or Continue.
bool ends_in_exit(const JN* block) {
  return block && !block->list.empty() && is_exit(block->list.back().get());
}

// src/flow.js `q`: no local declaration (no labels exist in the native AST).
bool splice_safe(const JN& block) {
  for (const auto& statement : block.list) {
    if (statement->kind == JK::LocalDeclaration || statement->kind == JK::LocalFunction) return false;
  }
  return true;
}

// src/flow.js `q` as JS sees it: synthetic wrappers (wrap_block) are already flattened there, so
// their contents count as direct statements. Labels also block splicing, as in flow.js `q`.
bool splice_safe_flat(const JN& block) {
  for (const auto& statement : block.list) {
    if (statement->kind == JK::LocalDeclaration || statement->kind == JK::LocalFunction ||
        statement->kind == JK::Label) {
      return false;
    }
    if (statement->kind == JK::Do && statement->qs && statement->a && !splice_safe_flat(*statement->a)) {
      return false;
    }
  }
  return true;
}

// src/flow.js `i`: the block is exactly one `if` statement.
bool single_if(const JN* block) {
  return block && block->list.size() == 1 && block->list[0]->kind == JK::If;
}

// src/flow.js `ak`: a multi-valued expression (call or vararg). Only these lose their parentheses.
bool multi_valued(const JN* node) {
  return node && (node->kind == JK::Call || node->kind == JK::MethodCall || node->kind == JK::Vararg);
}

// src/flow.js `m` with `k`: unwraps one Paren level in a slot when it wraps a multi-valued expression.
std::size_t unwrap_slot(NP& slot) {
  if (slot && slot->kind == JK::Paren && multi_valued(slot->a.get())) {
    slot = std::move(slot->a);
    return 1;
  }
  return 0;
}

// src/flow.js `o`: how many leading expressions may lose their parentheses. `limit` is the number
// of values the receiver takes (none for calls and returns).
std::size_t keepable_prefix(const std::vector<NP>& list, std::optional<std::size_t> limit) {
  const long long count = static_cast<long long>(list.size());
  if (count == 0) return 0;
  if (limit && static_cast<long long>(*limit) - count + 1 <= 1) return static_cast<std::size_t>(count);
  return static_cast<std::size_t>(count - 1);
}

// src/flow.js `n`: unwraps the first `limit` expressions of a list.
std::size_t unwrap_list(std::vector<NP>& list, std::size_t limit) {
  std::size_t count = 0;
  for (std::size_t d = 0; d < limit && d < list.size(); ++d) count += unwrap_slot(list[d]);
  return count;
}

}  // namespace

std::size_t drop_trailing_returns(JN& chunk) {
  std::size_t count = 0;
  auto drop = [&](JN& block) {
    if (!block.list.empty() && block.list.back()->kind == JK::Return && block.list.back()->list.empty()) {
      block.list.pop_back();
      count += 1;
    }
  };
  drop(chunk);
  auto enter = [&](JN& node) {
    if (node.kind == JK::Function && node.a) drop(*node.a);
  };
  preorder(chunk, enter);
  return count;
}

std::size_t drop_empty_else(JN& chunk) {
  std::size_t count = 0;
  auto enter = [&](JN& node) {
    if (node.kind == JK::If && node.els && node.els->list.empty()) {
      node.els.reset();
      count += 1;
    }
  };
  preorder(chunk, enter);
  return count;
}

std::size_t guard_else_blocks(JN& chunk) {
  std::size_t count = 0;
  auto enter = [&](JN& node) {
    if (node.kind != JK::Block) return;
    auto& list = node.list;
    for (std::size_t a = 0; a < list.size(); ++a) {
      JN* statement = list[a].get();
      if (statement->kind != JK::If || !ends_in_exit(statement->b.get()) || !statement->elifs.empty()) continue;
      JN* otherwise = statement->els.get();
      if (!otherwise || !splice_safe_flat(*otherwise) || single_if(otherwise)) continue;
      NP block = std::move(statement->els);
      std::vector<NP> moved = std::move(block->list);
      list.insert(list.begin() + static_cast<std::ptrdiff_t>(a + 1), std::make_move_iterator(moved.begin()),
                  std::make_move_iterator(moved.end()));
      count += 1;
    }
  };
  preorder(chunk, enter);
  return count;
}

std::size_t flatten_else_if(JN& chunk) {
  std::size_t count = 0;
  auto enter = [&](JN& node) {
    if (node.kind != JK::If) return;
    for (int round = 0; round < 1000; ++round) {
      if (!single_if(node.els.get())) break;
      NP inner = std::move(node.els->list[0]);
      node.elifs.emplace_back(std::move(inner->a), std::move(inner->b));
      for (auto& clause : inner->elifs) node.elifs.push_back(std::move(clause));
      node.els = std::move(inner->els);
      count += 1;
    }
  };
  preorder(chunk, enter);
  return count;
}

std::size_t unwrap_parens(JN& chunk) {
  std::size_t count = 0;
  auto enter = [&](JN& node) {
    switch (node.kind) {
      case JK::Index:
        count += unwrap_slot(node.a) + unwrap_slot(node.b);
        break;
      case JK::Call:
      case JK::MethodCall:
        count += unwrap_slot(node.a);
        count += unwrap_list(node.list, keepable_prefix(node.list, std::nullopt));
        break;
      case JK::Binary:
        count += unwrap_slot(node.a) + unwrap_slot(node.b);
        break;
      case JK::Unary:
      case JK::Paren:
        count += unwrap_slot(node.a);
        break;
      case JK::Table:
        for (std::size_t d = 0; d < node.list.size(); ++d) {
          JN& entry = *node.list[d];
          const bool keyed = entry.ekey;
          if (keyed) count += unwrap_slot(entry.a);
          const bool last = d + 1 == node.list.size();
          if (!last || keyed) count += unwrap_slot(entry.b);
        }
        break;
      case JK::If:
        count += unwrap_slot(node.a);
        for (auto& clause : node.elifs) count += unwrap_slot(clause.first);
        break;
      case JK::While:
        count += unwrap_slot(node.a);
        break;
      case JK::Repeat:
        count += unwrap_slot(node.b);
        break;
      case JK::NumericFor:
        count += unwrap_slot(node.a) + unwrap_slot(node.b) + unwrap_slot(node.c);
        break;
      case JK::Return:
        count += unwrap_list(node.list, keepable_prefix(node.list, std::nullopt));
        break;
      case JK::GenericFor:
        count += unwrap_list(node.list, keepable_prefix(node.list, 3));
        break;
      case JK::LocalDeclaration:
        count += unwrap_list(node.list, keepable_prefix(node.list, node.names.size()));
        break;
      case JK::Assignment:
        count += unwrap_list(node.list2, keepable_prefix(node.list2, node.list.size()));
        break;
      default:
        break;
    }
  };
  preorder(chunk, enter);
  return count;
}

std::size_t flatten_do_blocks(JN& chunk) {
  std::size_t count = 0;
  auto enter = [&](JN& node) {
    if (node.kind != JK::Block) return;
    std::vector<NP> out;
    for (auto& statement : node.list) {
      JN* body = statement->kind == JK::Do && statement->a ? statement->a.get() : nullptr;
      if (body && splice_safe(*body)) {
        for (auto& inner : body->list) out.push_back(std::move(inner));
        count += 1;
      } else {
        out.push_back(std::move(statement));
      }
    }
    node.list = std::move(out);
  };
  preorder(chunk, enter);
  return count;
}

}  // namespace js
}  // namespace prometheus
