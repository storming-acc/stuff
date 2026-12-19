#pragma once

// Port of the probes in src/flow.js module `an` (06-proxy): `aa` classifies a two-parameter
// function as a setter or getter of one table key by running it on a probe table, and `af`
// decides whether a parameterless function is pure (returns nothing and writes nothing).
// The binding-resolution path of `aa` (flow.js `w`, which follows Name bindings to a Function) is
// not ported yet; these entry points take the Function node directly.

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "js_ast.hpp"
#include "scope.hpp"

namespace prometheus {
namespace proxy {

// flow.js aa(a, b) with no resolution: "set", "get", or nullopt.
std::optional<std::string> classify_accessor(const js::JN& function, const std::string& key);

// flow.js af(a): true when the function takes no parameters, returns no values, and writes nothing.
bool pure_thunk(const js::JN& function);

// ---- binding layer (flow.js `W`, `Ge`, `Pn`, `ae`, `ab`, and the resolution in `w`) ------------

// flow.js W(chunk): the bindings assigned exactly once (by a declaration with an initializer, or by
// one assignment with no other write), with the expression that defines each. `order` is the walk
// order of the definitions (the JavaScript Map insertion order).
struct Definitions {
  std::vector<const js::Binding*> order;
  std::map<const js::Binding*, const js::JN*> value;  // the defining expression when collected
  std::map<const js::Binding*, js::NP*> slot;         // where the expression lives (none for local functions)
};
Definitions definitions(js::JN& root);

// flow.js Ge(map, binding): the defining expression, or nullptr.
const js::JN* definition(const Definitions& defs, const js::Binding* binding);

// flow.js ae(map): the bindings that hold the global setmetatable, directly or through aliases.
std::set<const js::Binding*> setmetatable_aliases(const Definitions& defs);

// flow.js ab: a proxy table created by setmetatable(table, meta) where meta has one entry setting
// the setter and one the getter of the table's single field (__index, or an arithmetic key).
struct ProxyTable {
  std::string field;     // the proxied field name
  js::S field16;         // the same name as UTF-16, for comparisons with Index keys
  std::string set_key;   // metatable key of the setter (flow.js Ci)
  std::string get_key;   // metatable key of the getter (flow.js Fi)
  const js::JN* init = nullptr;   // the table constructor's value (the initializer after rewriting)
  const js::JN* entry = nullptr;  // the table's single entry (flow.js at)
};
std::optional<ProxyTable> proxy_call(const js::JN& node, const std::set<const js::Binding*>& aliases,
                                     const Definitions& defs);

// Result of the 06-proxy pass (flow.js `at`): counters, then the notes and bumps it reports.
struct PassReport {
  long locals = 0;
  long reads = 0;
  long assignments = 0;
  long targets = 0;
  std::vector<std::pair<std::string, long>> notes;
  std::vector<std::pair<std::string, long>> bumps;
};

// flow.js 06-proxy `at`: unproxies single-field setmetatable tables whose field is accessed only
// through the setter and getter in the metatable. Rewrites `chunk` in place. `resolve` is the
// resolution step (flow.js `a.resolve()`); the caller keeps each resolution alive.
PassReport run_pass(js::JN& chunk, const std::function<void()>& resolve);

// flow.js aa(a, b, c) with the resolution of `w`: classifies the function a Name or expression
// denotes, following single-assignment bindings.
std::optional<std::string> classify_bound(const js::JN& node, const std::string& key, const Definitions& defs);

}  // namespace proxy
}  // namespace prometheus
