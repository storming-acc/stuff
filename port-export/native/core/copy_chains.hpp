#pragma once

// Port of src/flow.js module `y` (03-str's copy analysis, flow.js 4289-4418):
//   single_assignments  JS `W`  : the bindings written exactly once (by a local declaration or by a
//                                 single assignment), with the expression that gives each value.
//   lookup              JS `Ge` : the expression recorded for a binding, or null.
//   copy_targets        JS `Pn` : for each binding, the binding at the end of its chain of
//                                 single-assignment copies (`local b = a`), when that is not itself.
// Entries keep the insertion order of the JS Map, which the walk order fixes.

#include <map>
#include <utility>
#include <vector>

#include "js_ast.hpp"
#include "scope.hpp"

namespace prometheus {
namespace copychains {

struct SingleAssignments {
  std::vector<const js::Binding*> order;  // insertion order (the JS Map order)
  std::map<const js::Binding*, const js::JN*> value;  // binding -> expression that gives its value
};

// Requires a resolved chunk (js::resolve has been run on it).
SingleAssignments single_assignments(js::JN& chunk);

// JS `Ge(map, binding)`: the recorded expression, or null.
const js::JN* lookup(const SingleAssignments& map, const js::Binding* binding);

// JS `Pn(map)`: (binding, end of its copy chain) pairs, in the map's insertion order.
std::vector<std::pair<const js::Binding*, const js::Binding*>> copy_targets(const SingleAssignments& map);

}  // namespace copychains
}  // namespace prometheus
