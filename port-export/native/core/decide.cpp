#include "decide.hpp"

#include "lua_value.hpp"

#include <functional>
#include <optional>
#include <vector>

namespace prometheus {
namespace js {

std::size_t decide_logic(JN& chunk, Facts& facts) {
  std::size_t decided = 0;
  // Removed nodes stay alive until the pass ends, so the purity memo never sees a reused address.
  std::vector<NP> graveyard;
  std::function<void(NP&)> replace = [&](NP& slot) {
    if (!slot || slot->kind != JK::Binary) return;
    if (slot->str != u"and" && slot->str != u"or") return;
    JN* lhs = slot->a.get();
    const std::optional<bool> truth = lua::truthiness(lhs);
    if (!truth) return;
    // `g`: the left operand is dropped (and: truthy left; or: falsy left). The dropped operand must be pure.
    const bool g = slot->str == u"and" ? !*truth : *truth;
    JN* dropped = g ? slot->b.get() : slot->a.get();
    if (!dropped || !expression_pure(dropped, facts)) return;
    decided += 1;
    NP kept = std::move(g ? slot->a : slot->b);
    graveyard.push_back(std::move(slot));
    slot = std::move(kept);
  };
  for_each_child(chunk, [&](NP& child) { transform(child, replace); });
  return decided;
}

}  // namespace js
}  // namespace prometheus
