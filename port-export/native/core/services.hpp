#pragma once

// Port of src/flow.js 09-fmt sub-pass `services` (module `ar`): repeated `game:GetService("X")`
// calls on a global are gathered into one `local serviceN = game:GetService("X")` declaration
// per service, placed after the leading declarations of the chunk. Requires a resolved chunk.
// The caller re-resolves after a non-zero result, as the driver does.

#include "js_ast.hpp"

#include <cstddef>
#include <optional>

namespace prometheus {
namespace js {

// src/flow.js ar.Rs(): the expression is a `base:GetService("Name")` call on a global name.
bool is_service_call(const JN* node);

// Returns the number of rewritten or removed service calls and inserted declarations.
std::size_t gather_services(JN& chunk);

}  // namespace js
}  // namespace prometheus
