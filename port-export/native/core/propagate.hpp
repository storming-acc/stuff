#pragma once

// Port of src/flow.js 07-opt module `ap`, function `ar` (the `propagated` count of `au`): a local
// that is written once, with a literal value (nil, true, false, a number or a string), has its
// reads replaced by a copy of that literal. Chains through other locals that are written once from
// a local are followed, and a read chain that gets longer than one read is rejected when one of
// its reads is the base of an index, call or method call. A read must come after the write when
// the binding has more than one write. Requires a resolved chunk; the caller re-resolves.

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Returns the number of reads replaced (src/flow.js `propagated`).
std::size_t propagate_literals(JN& chunk);

}  // namespace js
}  // namespace prometheus
