#pragma once

// Port of src/flow.js 09-fmt sub-pass `tuples` (module `aw`, `ni` = `s`): `local t = {f()}` whose
// only reads are constant indices 1..k (k at most 8, every index present, no writes) becomes
// `local t1, t2, ... = f()`, and each `t[i]` read becomes the matching name. Requires a resolved
// chunk; the caller detaches the bindings afterwards.

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Returns the number of declarations that were rewritten (src/flow.js `s` return value).
std::size_t unpack_tuples(JN& chunk);

}  // namespace js
}  // namespace prometheus
