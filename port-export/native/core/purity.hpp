#pragma once

// Port of src/flow.js module ak (07-opt facts): the per-chunk Facts table (values, derived values,
// callees, filled stores and purity memo) and the purity predicates over expressions, statements
// and function bodies. Requires resolved bindings. The JavaScript names are noted on each function.

#include "js_ast.hpp"

#include <map>
#include <optional>
#include <set>
#include <vector>

namespace prometheus {
namespace js {

class Facts {
 public:
  explicit Facts(JN& chunk);

  // src/flow.js w.lt / w.ct / w.$s / w.Ms.
  const std::vector<JN*>* values_of(const Binding* binding) const;
  const std::vector<JN*>* callees_of(const Binding* binding) const;
  const std::vector<JN*>* filled_of(const Binding* binding) const;
  const std::vector<JN*>* values_or_derived(const Binding* binding) const;

  // src/flow.js w.Ni: the expression has no effect (value purity).
  bool pure_value(JN* expression);

  struct Loose {
    bool ok = false;
    std::set<const Binding*> cells;
  };
  std::map<const Binding*, std::vector<JN*>> values;
  std::map<const Binding*, std::vector<JN*>> derived;
  std::map<const Binding*, std::vector<JN*>> callees;
  std::map<const Binding*, std::vector<JN*>> filled;
  std::map<const JN*, bool> functions;   // purity memo, false while being computed
  std::map<const JN*, Loose> loose;      // purity of functions examined while collecting cells
  std::set<const Binding*>* cells = nullptr;  // src/flow.js module-level `q`
};

// src/flow.js ak.Ls: the expression has no side effect (calls are to pure callees).
bool expression_quiet(JN* expression, Facts& facts);
// src/flow.js ak.E: quiet and calls no function that reads a local.
bool expression_pure(JN* expression, Facts& facts);
// src/flow.js ak.Es: a call whose arguments are all stable values.
bool call_stable(JN* expression, Facts& facts);
// src/flow.js ak.sealed: a function whose names are all declared inside it (or are sealed calls).
bool sealed_function(JN* function, Facts& facts);
// src/flow.js ak.As: the locals reached through the alias chain of an expression, in order.
std::vector<const Binding*> alias_chain(JN* expression, Facts& facts);
// src/flow.js ak.ft: the locals a quiet expression may write through captured cells (nullopt when
// the expression is not quiet).
std::optional<std::set<const Binding*>> quiet_cells(JN* expression, Facts& facts);
// src/flow.js ak.Is: the locals a write target may touch through captured cells (nullopt when not
// safe).
std::optional<std::set<const Binding*>> target_cells(JN* expression, Facts& facts);

}  // namespace js
}  // namespace prometheus
