#pragma once

// Port of src/flow.js 09-fmt sub-pass `husks` (module `au`, `Ys` = `ak`): removes every `local`
// statement with no names, the husks that earlier sub-passes leave behind when they move a name
// out of its declaration. The chunk is not required to be resolved.

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Returns the number of husks removed (src/flow.js `ak` return value).
std::size_t drop_husks(JN& chunk);

}  // namespace js
}  // namespace prometheus
