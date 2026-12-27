#pragma once

// JavaScript-shaped syntax tree used by the recovery passes and the unparser.
// It mirrors the node shapes of src/flow.js (Kind names and fields).

#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace prometheus {
namespace js {

using S = std::u16string;


enum class JK {
  Block, Nil, True, False, Vararg, Number, String, Name, Function, Table, Entry,
  Binary, Unary, Index, Call, MethodCall, Paren,
  LocalDeclaration, LocalFunction, FunctionDeclaration, Assignment, CallStatement,
  Return, Break, Continue, Do, While, Repeat, If, NumericFor, GenericFor,
  Goto, Label,
};

struct JN;
struct Binding;
using NP = std::unique_ptr<JN>;

struct JN {
  JK kind;
  S str;               // Name, String value, operator, method, local function name, loop variable
  double num = 0;      // Number value
  bool w = false;      // Function: trailing vararg
  bool ee = false;     // FunctionDeclaration: method colon form
  bool ekey = false;   // Entry: keyed field
  bool qs = false;     // Do: synthetic wrapper from the if-cleanup pass (flattened later)
  std::vector<S> names;  // Function params, LocalDeclaration names, GenericFor variables
  NP a, b, c, d, els;     // generic children; see lowering for each kind
  std::vector<NP> list;   // Block statements, call args, expressions, table entries, targets
  std::vector<NP> list2;  // Assignment expressions
  std::vector<std::pair<NP, NP>> elifs;  // If: (condition, block)
  Binding* binding = nullptr;             // Name reference, LocalFunction and NumericFor declarations (scope.hpp)
  std::vector<Binding*> bindings;         // LocalDeclaration, GenericFor and Function declarations (scope.hpp)
  explicit JN(JK k) : kind(k) {}
};


// Visits the child slots of a node in the order of src/traversal.js CHILDREN. Table entries
// are transparent: their key and value slots are visited directly, as in the reference.
template <class F>
void for_each_child(JN& node, F&& visit) {
  auto each = [&](std::vector<NP>& list) { for (auto& child : list) visit(child); };
  switch (node.kind) {
    case JK::Block: case JK::LocalDeclaration: case JK::Return: case JK::GenericFor:
      each(node.list);
      if (node.kind == JK::GenericFor && node.a) visit(node.a);
      return;
    case JK::Call: case JK::MethodCall:
      if (node.a) visit(node.a);
      each(node.list);
      return;
    case JK::Assignment:
      each(node.list);
      each(node.list2);
      return;
    case JK::Table:
      for (auto& entry : node.list) {
        if (entry->a) visit(entry->a);
        if (entry->b) visit(entry->b);
      }
      return;
    case JK::If:
      if (node.a) visit(node.a);
      if (node.b) visit(node.b);
      for (auto& clause : node.elifs) {
        visit(clause.first);
        visit(clause.second);
      }
      if (node.els) visit(node.els);
      return;
    case JK::NumericFor:
      if (node.a) visit(node.a);
      if (node.b) visit(node.b);
      if (node.c) visit(node.c);
      if (node.d) visit(node.d);
      return;
    case JK::FunctionDeclaration: case JK::Binary: case JK::Index: case JK::While: case JK::Repeat:
      if (node.a) visit(node.a);
      if (node.b) visit(node.b);
      return;
    case JK::LocalFunction: case JK::Unary: case JK::Paren: case JK::Function: case JK::CallStatement:
    case JK::Do:
      if (node.a) visit(node.a);
      return;
    default:
      return;
  }
}

// Post-order rewrite like src/traversal.js transform(): children are rewritten first, then
// `replace` may swap the node in its parent slot. Returns true when the slot was replaced.
template <class F>
void transform(NP& slot, F& replace) {
  if (!slot) return;
  for_each_child(*slot, [&](NP& child) { if (child) transform(child, replace); });
  replace(slot);
}

// Edge handed to src/traversal.js walk() callbacks: the parent node, the child field name and,
// for list fields, the index inside it. `node` is the visited node itself.
struct WalkEdge {
  JN* parent = nullptr;
  const char* key = nullptr;
  long index = -1;
};

// Pre-order walk matching src/traversal.js walk(): `enter(node, edge)` is called for every node
// before its children; `edge` is null for the root. Children are visited in source order.
// Callers may also pass a one-argument visitor (node only) for plain traversals.
template <class F>
void walk(JN& node, F&& enter, WalkEdge* edge = nullptr) {
  // A visitor returning bool prunes the node's children when it returns false (src/traversal.js walk()).
  bool descend = true;
  if constexpr (std::is_invocable_v<F&, JN*, WalkEdge*>) {
    if constexpr (std::is_same_v<std::invoke_result_t<F&, JN*, WalkEdge*>, bool>) {
      descend = enter(&node, edge);
    } else {
      enter(&node, edge);
    }
  } else {
    if constexpr (std::is_same_v<std::invoke_result_t<F&, JN&>, bool>) {
      descend = enter(node);
    } else {
      enter(node);
    }
  }
  if (!descend) return;
  for_each_child(node, [&](NP& child) {
    WalkEdge child_edge{&node, "", -1};
    walk(*child, enter, &child_edge);
  });
}

// src/traversal.js collect(): every node in pre-order for which `test` returns true.
template <class F>
std::vector<JN*> collect(JN& node, F&& test) {
  std::vector<JN*> out;
  walk(node, [&](JN* current, WalkEdge*) {
    if (test(*current)) out.push_back(current);
  });
  return out;
}

}  // namespace js
}  // namespace prometheus
