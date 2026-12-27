#pragma once

// Port of src/flow.js module `as` (shared predicates of the 09-fmt sub-passes): side-effect
// freedom, read sets, declaration counts per name, and the shape checks for single assignments
// and single local declarations. Requires resolved bindings where noted.

#include "js_ast.hpp"

#include <map>
#include <optional>
#include <set>
#include <string>

namespace prometheus {
namespace js {

// src/flow.js y.bare(): the expression under any parentheses.
JN* bare(JN* node);
const JN* bare(const JN* node);

// src/flow.js au.i / at.m: a local or parameter binding (not a global). Null is not local.
bool is_local(const Binding* binding);

// Detaches the expression under any parentheses from `slot` (src/flow.js `y.bare`, moved out so it
// can be placed in a new statement). The slot keeps the emptied parentheses; callers drop them with
// the statement they belong to.
NP take_bare(NP& slot);

// src/flow.js as.quiet(): an expression whose evaluation cannot have side effects (absent counts
// as quiet). Tables are quiet when every key and value is.
bool quiet(const JN* node);

// src/flow.js as.Ds(): the statements of `root` that run before `target` and are not ancestors of
// it are all quiet. False when `target` is not inside `root`.
bool quiet_before(const JN& root, const JN* target);

// src/flow.js as.Ps(): the bindings read (not only written) inside `root`.
std::set<const Binding*> names_read(JN& root);

// src/flow.js as.gt(): how many distinct bindings declare each name in `root`.
std::map<S, std::size_t> declaration_counts(JN& root);

// src/flow.js as.unshadowed(): exactly one binding declares `name`.
bool unshadowed(const std::map<S, std::size_t>& counts, const S& name);

struct SingleAssignment {
  JN* target;  // the bare Name target, bound
  JN* value;
};
// src/flow.js as.js(): `name = value` with one target and one value, the target a bound name.
std::optional<SingleAssignment> single_assignment(JN* statement);

struct SingleLocal {
  Binding* binding;
  S name;
  JN* value;
};
// src/flow.js as.sn(): `local name = value` with one name and one value.
std::optional<SingleLocal> single_local(JN* statement);

// src/flow.js as.zs(): a `do end` with no statements.
bool empty_do(const JN* statement);

// Every name that appears in `root` as a use, a binding or a declared parameter (src/flow.js
// av.n and ar.r): Name, local function, numeric loop variable, local, loop and parameter names.
std::set<S> chunk_names(JN& root);

// src/flow.js au.al (negated): some Name node under `root` has this spelling (functions included).
bool mentions_spelling(JN& root, const S& name);

// src/flow.js au.u / at.i: the parent of every node under `root` (the root has no entry).
std::map<const JN*, JN*> parent_map(JN& root);

// src/flow.js av.o(taken, base): the first `base<k>` (k = 1, 2, ...) not in `taken`, which is then
// added to `taken`.
S fresh_name(std::set<S>& taken, const S& base);

}  // namespace js
}  // namespace prometheus
