#pragma once

// Scope resolver ported from src/flow.js (module `j`, resolve()). It attaches a Binding to
// every Name reference and declaration, and records reads, writes and captures, so passes
// can compare binding identity and detect globals the same way the JavaScript does.

#include "js_ast.hpp"

#include <map>
#include <memory>
#include <vector>

namespace prometheus {
namespace js {


struct Binding {
  enum class Kind { Local, Param, Global };
  int id = 0;                  // creation order, the same order as the JavaScript resolver's Cn list
  S name;
  Kind kind = Kind::Local;
  int level = 0;               // resolver function depth of the declaring scope (globals: 0)
  std::vector<JN*> reads;
  std::vector<JN*> writes;
  bool captured = false;
  // src/flow.js Binding.declaration / .initializer: the statement or Function that declares the
  // name (null for globals), and the statement whose value initialises it (local and local
  // function declarations only). Passes rewrite both, so they are not const.
  JN* declaration = nullptr;
  JN* initializer = nullptr;
};

// A lexical scope: declared names, with parent links for lookup.
struct Scope {
  Scope* parent = nullptr;
  int level = 0;
  std::map<S, Binding*> bindings;

  Binding* lookup(const S& name) {
    for (Scope* scope = this; scope; scope = scope->parent) {
      const auto found = scope->bindings.find(name);
      if (found != scope->bindings.end()) return found->second;
    }
    return nullptr;
  }
};

struct Resolution {
  std::vector<std::unique_ptr<Binding>> bindings;  // every declared binding and global, in creation order
  std::map<S, Binding*> globals;
  std::vector<std::unique_ptr<Scope>> scopes;
};

// Resolves a chunk body (the Block returned by lower_chunk). Owns all bindings and scopes.
Resolution resolve(JN& body);

// src/flow.js D(node): a Name that has no binding or a global binding.
bool is_global_name(const JN* node);

// Clears every binding pointer and binding list in the tree. Call before the Resolution that owns
// the bindings is destroyed, so no node keeps a dangling pointer.
void detach_bindings(JN& body);

}  // namespace js
}  // namespace prometheus
