#pragma once

#include "js_ast.hpp"

#include <cstddef>
#include <map>

namespace prometheus {
namespace engine {
class Context;
}

namespace name10 {

// flow.js bd.plan: the suggested-word/allocator plan (exposed for tests).
void plan_names(js::JN& chunk, std::map<const js::Binding*, js::S>& chosen,
                std::size_t& described);

// Port of src/flow.js module `bd` (the 10-name pass): build the naming plan, apply it, and
// emit the `named N local(s) from the code` note plus the name.* bumps.
void run(engine::Context& ctx);

}  // namespace name10
}  // namespace prometheus
