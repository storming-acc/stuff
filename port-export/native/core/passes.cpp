#include "passes.hpp"

#include "format.hpp"
#include "lua_value.hpp"

#include <set>

namespace prometheus {
namespace js {
namespace {

// src/flow.js 01-wrap, function d(block): the callee of a trailing `return (function() ... end)(args)`.
const JN* wrapper_function(const JN& block) {
  if (block.list.empty()) return nullptr;
  const JN& last = *block.list.back();
  if (last.kind != JK::Return || last.list.size() != 1) return nullptr;
  const JN* call = last.list[0].get();
  if (!call || call->kind != JK::Call) return nullptr;
  const JN* callee = call->a.get();
  while (callee && callee->kind == JK::Paren) callee = callee->a.get();
  // The JS checks params.length === 0. Its params hold named parameters only; the vararg flag is separate.
  if (!callee || callee->kind != JK::Function || !callee->names.empty()) return nullptr;
  for (const auto& arg : call->list) {
    if (arg->kind != JK::Vararg) return nullptr;
  }
  return call->list.size() > 1 ? nullptr : callee;
}

}  // namespace
}  // namespace js

js::NP lower_chunk(const Node& chunk) {
  return js::lower_block_public(*chunk.children.front());
}

std::u16string unparse_block(const js::JN& block) { return js::unparse_block_public(block); }

namespace passes {

std::size_t unwrap_layers(js::JN& block) {
  std::size_t layers = 0;
  for (;;) {
    const js::JN* function = js::wrapper_function(block);
    if (!function) break;
    // Replace the trailing return with the wrapped function's statements, as the JS splice does.
    js::NP last = std::move(block.list.back());
    block.list.pop_back();
    js::JN* body = last->list[0]->a.get();
    while (body->kind == js::JK::Paren) body = body->a.get();
    for (auto& statement : body->a->list) block.list.push_back(std::move(statement));
    layers += 1;
    if (layers > 64) break;
  }
  return layers;
}

namespace {

// The 02-fold replacement: src/flow.js ar(), with the pass's default operator sets.
struct Folder {
  std::size_t count = 0;
  // The operators the fold rewrites (src/flow.js `g` and `h` by default; `i` and `j` for 07-opt).
  std::set<std::u16string> binary;
  std::set<std::u16string> unary;

  void operator()(js::NP& slot) {
    js::JN& node = *slot;
    if (node.kind == js::JK::Binary) {
      if (!binary.count(node.str)) return;
      const auto d = lua::literal_value(*node.a);
      const auto e = lua::literal_value(*node.b);
      if (!d || !e) return;
      const auto folded = lua::fold_binary(node.str, *d, *e);
      if (!folded) return;
      slot = lua::value_node(*folded);
      count += 1;
    } else if (node.kind == js::JK::Unary) {
      if (!unary.count(node.str)) return;
      const auto c = lua::literal_value(*node.a);
      if (!c) return;
      const auto folded = lua::fold_unary(node.str, *c);
      if (!folded) return;
      slot = lua::value_node(*folded);
      count += 1;
    } else if (node.kind == js::JK::Paren) {
      if (!node.a || !lua::literal_value(*node.a)) return;
      // Move the child out before the old slot (owning this node) is overwritten.
      js::NP inner = std::move(node.a);
      slot = std::move(inner);
      count += 1;
    }
  }
};

}  // namespace

std::size_t fold_constants(js::JN& block) {
  Folder folder;
  folder.binary = {u"+", u"-", u"*", u"/", u"%", u"^", u".."};
  folder.unary = {u"-"};
  js::for_each_child(block, [&](js::NP& child) { js::transform(child, folder); });
  return folder.count;
}

std::size_t fold_optimizer(js::JN& block) {
  // src/flow.js 02-fold `ar` called from 07-opt with { binary: i, unary: j }.
  Folder folder;
  folder.binary = {u"+", u"-", u"*", u"/", u"%", u"^", u"..", u"==", u"~=", u"<", u"<=", u">", u">=", u"and", u"or"};
  folder.unary = {u"-", u"not"};
  js::for_each_child(block, [&](js::NP& child) { js::transform(child, folder); });
  return folder.count;
}

}  // namespace passes
}  // namespace prometheus
