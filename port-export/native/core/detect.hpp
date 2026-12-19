#pragma once

// Port of src/flow.js module `m` (flow.js 1849–2453): the parent map (`tr`), the binding of an
// unparenthesised Name (`de`), the move-carrier queries (`carries`) and the Prometheus VM
// instance detector (`detect`). The detector is what 04-lift (module `am`) lifts and what the
// pipeline driver (module `bg`) uses as its "stack another layer" test.

#include "js_ast.hpp"
#include "scope.hpp"

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace prometheus {
namespace detect {

using js::Binding;
using js::JN;

// flow.js `m` collect(): writes and moves recorded while walking the chunk.
struct Collect {
  std::map<const Binding*, std::vector<JN*>> writes;   // binding -> written value nodes (may be null)
  std::map<const Binding*, std::vector<const Binding*>> moves;  // source binding -> moved-into bindings
  // flow.js b.carriers: cached move-reachability sets, keyed by source binding.
  std::map<const Binding*, std::set<const Binding*>> carriers;
};

// flow.js `ab`: the 4-parameter dispatcher container of a VM instance.
struct VmDesc {
  JN* fn = nullptr;               // the dispatcher Function
  JN* dispatch = nullptr;         // its leading dispatch `while`
  std::vector<const Binding*> registers;
  const Binding* spill = nullptr;
  const Binding* Fn = nullptr;    // binding of the final call's base
  const Binding* Yt = nullptr;    // binding of the final call's first argument
  const Binding* pos = nullptr;   // the dispatch state binding
  const Binding* args = nullptr;
  const Binding* upvals = nullptr;
  const Binding* qn = nullptr;
  std::function<bool(const JN*)> Qt;  // q(upvals): predicate over Name nodes
};

// flow.js `ac`: a closure creator found inside the wrapper.
struct CreatorInfo {
  JN* fn = nullptr;        // the creator Function
  long arity = 0;          // parameters of its inner function
  bool vararg = false;     // its table argument is `{...}`
  const Binding* _e = nullptr;  // the environment-ish binding it reads (`_e`)
};

// flow.js `au` detect(): one validated VM instance, or a rejection reason.
struct Instance {
  JN* wrapper = nullptr;   // the wrapper Function (`wrapper`)
  JN* fe = nullptr;        // the wrapper invocation Call (`fe`)
  VmDesc container;        // the 4-parameter dispatcher descriptor (`container`)
  const Binding* nr = nullptr;  // the container's name binding (`nr`)
  // `roles`: role name -> binding. Roles are the wrapper's arguments classified by flow.js `y`
  // (varargs, env, unpack, ...), plus fallbacks.
  std::vector<std::pair<std::string, const Binding*>> roles;
  std::map<const Binding*, CreatorInfo> creators;  // name binding -> creator (`creators`)
  // `T`: resolves a Call base to its creator (through aliases).
  // `upvalues` (`p`): the allocation analysis of the container's upvalue table.
  struct Upvalues {
    const Binding* alloc = nullptr;
    const Binding* counter = nullptr;
    const Binding* refs = nullptr;
    const Binding* table = nullptr;
    // q(...): predicates over Name nodes — "this binding's value reaches the node" (flow.js
    // Xt/Zt/Mn). Null-safe: a missing binding yields a predicate that is always false.
    std::function<bool(const JN*)> Xt;
    std::function<bool(const JN*)> Zt;
    std::function<bool(const JN*)> Mn;
    std::vector<const Binding*> helpers;  // af(...)
    std::function<bool(const JN*)> Jt;    // r(helpers): predicate over Name nodes
  };
  std::unique_ptr<Upvalues> upvalues;
  const Binding* env = nullptr;  // the environment argument binding (`k.env`)
  struct Entry {
    double O = 0;               // the closure id (`O`)
    const Binding* gi = nullptr;
    bool vararg = false;
    long arity = 0;
    JN* er = nullptr;           // optional second argument of the creator call
    JN* call = nullptr;         // the outer call site
  } entry;
  // `T` for this instance: Call base -> creator, or null.
  std::function<const CreatorInfo*(const JN*)> resolve_creator;
};

struct Result {
  std::vector<std::unique_ptr<Instance>> instances;
  std::vector<std::pair<JN*, std::string>> rejected;  // container Function -> reason
  std::map<JN*, JN*> parents;
  // The collect the instance closures capture (flow.js keeps the moves Map alive through them).
  std::shared_ptr<Collect> state;
};

// flow.js `m` collect() plus the parent map and function list (the `m` walk of flow.js 1874).
Collect collect(JN& chunk, std::map<JN*, JN*>& parents, std::vector<JN*>& functions);

// flow.js `tr` (k): parent map of every non-root node.
std::map<JN*, JN*> parent_map(JN& chunk);

// flow.js `de` (j): the binding of an unparenthesised Name, or null.
const Binding* de(const JN* node);

// flow.js `carries`/`p`: whether the value of `source` reaches the node's binding through
// move edges of `moves`. Carriers are cached on the Collect like the reference's b.carriers.
bool carries_value(const JN* node, const Binding* source, Collect& state);

// flow.js `detect` (au): find every Prometheus VM instance in the (resolved) chunk.
Result detect(JN& chunk);

}  // namespace detect
}  // namespace prometheus
