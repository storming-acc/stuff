#pragma once

// Port of the 09-fmt driver (src/flow.js module `bb`, export `run` = `s`). It runs up to eight
// rounds of the sub-passes in the reference order, re-resolving the chunk after every change, then
// the round-end group (idioms, eliminate, unwanted, merge). A round that changes nothing ends the
// loop. The jumps and tails sub-passes are goto-only and are not run (see MIGRATION.md).
// Requires a chunk that is not resolved; the bindings are detached on return.

#include "js_ast.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace prometheus {
namespace js {

// Returns the total number of changes (the sum of the reference's counter bumps).
// `per_pass`, when given, receives one count per sub-pass in flow.js bb.PASSES order (without
// jumps and tails) so the driver can build the 09-fmt note and beautify.* bumps.
std::size_t beautify(JN& chunk, std::vector<std::size_t>* per_pass = nullptr);

// The flow.js bb.PASSES keys aligned with the per-pass counts above (excluding the round-end
// group, which the reference reports as eliminated/merged/idioms/unwanted).
const std::vector<std::string>& beautify_pass_keys();

}  // namespace js
}  // namespace prometheus
