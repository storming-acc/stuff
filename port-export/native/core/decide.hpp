#pragma once

// Port of src/flow.js 07-opt module `ap`, function `ae` (the `decided` count of `au`): an `and` or
// `or` whose left operand has a known truthiness is replaced by the operand that it keeps, when the
// operand it drops is pure (purity facts `E`, see purity.hpp). Requires a resolved chunk and the
// purity facts of that chunk. Returns the number of decisions.

#include "js_ast.hpp"
#include "purity.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

std::size_t decide_logic(JN& chunk, Facts& facts);

}  // namespace js
}  // namespace prometheus
