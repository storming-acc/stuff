#pragma once

// Port of src/flow.js 09-fmt sub-pass `idioms` (module `aj`, export `run` = `bh`): rewrites common
// Lua idioms into simpler equivalents. `x = p or j` from a guarded assignment, `while` loops with
// a counter and a break test into numeric `for` loops, `pairs`/`next` loops into generic `for`
// loops, unpacking of `{f()}` tables and `{...}` varargs, and `string.f(s, ...)` into `s:f(...)`.
// Requires a resolved chunk. Returns the number of rewrites (src/flow.js `bh` return value).

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

std::size_t run_idioms(JN& chunk);

}  // namespace js
}  // namespace prometheus
