#pragma once

// Port of src/flow.js module z (K = writes, U = reads) and module w (Writes, Mr) used by the 07-opt
// simplifier. The read set follows the reference's evaluation order: a binding is a read only if no
// earlier write (in that order) has already written it.

#include "js_ast.hpp"
#include "scope.hpp"

#include <map>
#include <optional>
#include <set>
#include <vector>

namespace prometheus {
namespace js {

using BindingSet = std::set<const Binding*>;

// src/flow.js z.K: bindings written inside `root`. With `include_nested` false, nested functions
// are skipped (their parameters are not declared either). `copies` maps a binding to the binding it
// copies (may be null). `locals`, when set, collects every binding declared inside `root`.
BindingSet collect_writes(JN& root, bool include_nested, const std::map<const Binding*, const Binding*>* copies,
                          BindingSet* locals);

// src/flow.js z.U: bindings read inside `root` before they are written, in evaluation order.
BindingSet collect_reads(JN& root, bool include_nested = true);

// src/flow.js w.Mr: every binding declared anywhere in `root` (parameters, locals, loop variables).
BindingSet declared_bindings(JN& root);

// src/flow.js w.Writes: per-function effects over the whole chunk (direct facts, carriers of
// function-valued bindings, and the transitive closure of reads and writes).
class Writes {
 public:
  Writes(JN& chunk, const std::map<const Binding*, const Binding*>* copies);

  // Transitive reads and writes of a function (src/flow.js `effects`).
  struct Effects {
    BindingSet reads;
    BindingSet writes;
    std::optional<BindingSet> free;
  };
  const Effects& effects(const JN* fn);

  // src/flow.js `Fr`: reads that are not written by the function.
  const BindingSet& free_reads(const JN* fn);
  // src/flow.js `Dn`: writes of the function.
  const BindingSet& writes_of(const JN* fn);
  // src/flow.js `of`: writes of `node` plus the writes of every function a read binding carries.
  BindingSet writes_of_node(JN& node, const BindingSet& reads);
  // src/flow.js `Rn`: functions carried by a binding.
  const std::set<const JN*>& carriers_of(const Binding* binding) const;

 private:
  struct Facts {
    BindingSet reads;
    BindingSet writes;
  };
  void collect(JN& node);
  Facts summarise(JN* fn);
  JN* chunk_;
  const std::map<const Binding*, const Binding*>* copies_;
  std::map<const Binding*, std::set<const JN*>> carriers_;
  std::map<const JN*, Facts> direct_;
  std::map<const JN*, Effects> resolved_;
  std::set<const JN*> empty_functions_;
};

}  // namespace js
}  // namespace prometheus
