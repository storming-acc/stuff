#pragma once

// Node constructors shared by the newly ported passes (04-lift, 10-name, the pipeline driver,
// newvm and the bridge). They mirror the exports of src/flow.js module `e` (flow.js 380–560):
// block, nil, boolean, number, string, vararg, name, paren, binary, unary, index, call, table,
// func, R (local declaration), assignment, X (call statement), I (return), Ee (break), Z (if),
// ae (while), bn (repeat), plus the predicates d (call-like) and kn (expression).

#include "js_ast.hpp"

#include <utility>
#include <vector>

namespace prometheus {
namespace js {

inline NP make_block(std::vector<NP> statements = {}) {
  auto out = std::make_unique<JN>(JK::Block);
  // Empty statement slots (no rendered statement) carry no Lua meaning; drop them.
  for (auto& st : statements)
    if (st) out->list.push_back(std::move(st));
  return out;
}

inline NP make_nil() { return std::make_unique<JN>(JK::Nil); }

inline NP make_boolean(bool value) { return std::make_unique<JN>(value ? JK::True : JK::False); }

inline NP make_number(double value) {
  auto out = std::make_unique<JN>(JK::Number);
  out->num = value;
  return out;
}

inline NP make_string(const S& value) {
  auto out = std::make_unique<JN>(JK::String);
  out->str = value;
  return out;
}

inline NP make_vararg() { return std::make_unique<JN>(JK::Vararg); }

inline NP make_name(const S& name) {
  auto out = std::make_unique<JN>(JK::Name);
  out->str = name;
  return out;
}

inline NP make_paren(NP expression) {
  auto out = std::make_unique<JN>(JK::Paren);
  out->a = std::move(expression);
  return out;
}

inline NP make_binary(const S& op, NP lhs, NP rhs) {
  auto out = std::make_unique<JN>(JK::Binary);
  out->str = op;
  out->a = std::move(lhs);
  out->b = std::move(rhs);
  return out;
}

inline NP make_unary(const S& op, NP argument) {
  auto out = std::make_unique<JN>(JK::Unary);
  out->str = op;
  out->a = std::move(argument);
  return out;
}

inline NP make_index(NP base, NP key) {
  auto out = std::make_unique<JN>(JK::Index);
  out->a = std::move(base);
  out->b = std::move(key);
  return out;
}

inline NP make_call(NP base, std::vector<NP> args = {}) {
  auto out = std::make_unique<JN>(JK::Call);
  out->a = std::move(base);
  out->list = std::move(args);
  return out;
}

inline NP make_method_call(NP base, const S& method, std::vector<NP> args = {}) {
  auto out = std::make_unique<JN>(JK::MethodCall);
  out->a = std::move(base);
  out->str = method;
  out->list = std::move(args);
  return out;
}

// Table entries carry their type in `ekey`: item entries have no key, keyed entries do.
inline NP make_table(std::vector<NP> entries = {}) {
  auto out = std::make_unique<JN>(JK::Table);
  out->list = std::move(entries);
  return out;
}

inline NP make_entry(NP key, NP value) {
  auto out = std::make_unique<JN>(JK::Entry);
  out->ekey = key != nullptr;
  if (key) out->a = std::move(key);
  out->b = std::move(value);
  return out;
}

inline NP make_item(NP value) { return make_entry(nullptr, std::move(value)); }

inline NP make_func(std::vector<S> params, NP body, bool trailing_vararg = false) {
  auto out = std::make_unique<JN>(JK::Function);
  out->names = std::move(params);
  out->a = body ? std::move(body) : make_block();
  out->w = trailing_vararg;
  return out;
}

// flow.js R(names, expressions): a local declaration. `bindings` is filled by resolve().
inline NP make_local_declaration(std::vector<S> names, std::vector<NP> expressions = {}) {
  auto out = std::make_unique<JN>(JK::LocalDeclaration);
  out->names = std::move(names);
  out->list = std::move(expressions);
  return out;
}

inline NP make_assignment(std::vector<NP> targets, std::vector<NP> expressions) {
  auto out = std::make_unique<JN>(JK::Assignment);
  out->list = std::move(targets);
  out->list2 = std::move(expressions);
  return out;
}

inline NP make_call_statement(NP expression) {
  auto out = std::make_unique<JN>(JK::CallStatement);
  out->a = std::move(expression);
  return out;
}

inline NP make_return(std::vector<NP> expressions = {}) {
  auto out = std::make_unique<JN>(JK::Return);
  out->list = std::move(expressions);
  return out;
}

inline NP make_break() { return std::make_unique<JN>(JK::Break); }

inline NP make_while(NP condition, NP body) {
  auto out = std::make_unique<JN>(JK::While);
  out->a = std::move(condition);
  out->b = std::move(body);
  return out;
}

inline NP make_repeat(NP body, NP condition) {
  auto out = std::make_unique<JN>(JK::Repeat);
  out->a = std::move(body);
  out->b = std::move(condition);
  return out;
}

// flow.js Z(condition, body, clauses, els): an if with elseif clauses and an optional else.
inline NP make_if(NP condition, NP body, std::vector<std::pair<NP, NP>> clauses = {},
                  NP els = nullptr) {
  auto out = std::make_unique<JN>(JK::If);
  out->a = std::move(condition);
  out->b = std::move(body);
  out->elifs = std::move(clauses);
  out->els = std::move(els);
  return out;
}

// flow.js `d`: Call, MethodCall and Vararg — the expressions that may need parentheses when
// embedded (flow.js `ce` in the printer, call_like() in format.cpp).
inline bool is_call_like(const JN* node) {
  return node && (node->kind == JK::Call || node->kind == JK::MethodCall ||
                  node->kind == JK::Vararg);
}

// flow.js `kn`: every expression kind (the `d` set of flow.js module `e`).
inline bool is_expression(const JN* node) {
  if (!node) return false;
  switch (node->kind) {
    case JK::Nil: case JK::True: case JK::False: case JK::Number: case JK::String:
    case JK::Vararg: case JK::Function: case JK::Table: case JK::Binary: case JK::Unary:
    case JK::Index: case JK::Call: case JK::MethodCall: case JK::Name: case JK::Paren:
      return true;
    default:
      return false;
  }
}

// flow.js `Y`: the literal kinds (Nil, True, False, Number, String).
inline bool is_literal(const JN* node) {
  return node && (node->kind == JK::Nil || node->kind == JK::True || node->kind == JK::False ||
                  node->kind == JK::Number || node->kind == JK::String);
}

// flow.js unparen: strips Paren wrappers.
inline const JN* unparen(const JN* node) {
  while (node && node->kind == JK::Paren) node = node->a.get();
  return node;
}

inline JN* unparen(JN* node) {
  while (node && node->kind == JK::Paren) node = node->a.get();
  return node;
}

}  // namespace js
}  // namespace prometheus
