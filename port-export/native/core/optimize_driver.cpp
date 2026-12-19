#include "optimize_driver.hpp"

#include "cleanup.hpp"
#include "decide.hpp"
#include "idioms.hpp"
#include "passes.hpp"
#include "predicates.hpp"
#include "propagate.hpp"
#include "purity.hpp"
#include "scope.hpp"
#include "simplify.hpp"
#include "stores.hpp"
#include "unwanted.hpp"

namespace prometheus {
namespace js {

void optimize_chunk(JN& chunk, OptimizeStats& stats, CleanupCounts* cleanup) {
  Resolution resolution;
  // a.resolve(): the previous bindings are cleared from the tree before the new resolution replaces them.
  auto resolve_now = [&]() {
    detach_bindings(chunk);
    resolution = resolve(chunk);
  };
  for (int pass = 0; pass < 24; ++pass) {
    resolve_now();
    std::size_t edits = 0;
    auto changed = [&](std::size_t count) {
      edits += count;
      if (count) resolve_now();
    };

    const std::size_t idioms = run_idioms(chunk);
    stats.idioms += idioms;
    changed(idioms);

    const std::size_t propagated = propagate_literals(chunk);
    stats.propagated += propagated;
    changed(propagated);

    // The global-name pass only rewrites reads through an unbound _ENV.
    if (resolution.globals.count(u"_ENV")) {
      const std::size_t globals = rewrite_env_globals(chunk);
      stats.globals += globals;
      changed(globals);
    }

    Facts facts(chunk);
    const std::size_t folded = passes::fold_optimizer(chunk);
    stats.decided += folded;
    edits += folded;
    const std::size_t decided = decide_logic(chunk, facts);
    stats.decided += decided;
    edits += decided;

    // ac.run (05-if) resolves its own input and detaches the bindings when it returns.
    // The reference accumulates its counters through the guards.* stats; surface them here.
    const CleanupCounts internal = cleanup_if(chunk);
    if (cleanup) {
      cleanup->guards += internal.guards;
      cleanup->constants += internal.constants;
      cleanup->loops += internal.loops;
      cleanup->watermarks += internal.watermarks;
      cleanup->unreachable += internal.unreachable;
    }
    edits += internal.constants;
    resolve_now();

    const std::size_t eliminated = eliminate_statements(chunk, facts, stats.eliminated);
    changed(eliminated);

    const std::size_t dead = dead_stores(chunk);
    stats.stores += dead;
    changed(dead);

    const std::size_t nil = drop_nil_stores(chunk);
    stats.stores += nil;
    changed(nil);

    Facts unwanted_facts(chunk);
    const std::size_t unwanted = remove_unwanted(chunk, unwanted_facts);
    stats.unwanted += unwanted;
    changed(unwanted);

    const std::size_t merged = merge_declarations(chunk);
    stats.merged += merged;
    edits += merged;
    const std::size_t parens = unwrap_plain_parens(chunk);
    stats.parens += parens;
    edits += parens;

    const std::size_t before = stats.fold_count;
    stats.fold_count += passes::fold_constants(chunk);
    if (!edits && stats.fold_count == before) break;
  }
  stats.loops += drop_unit_steps(chunk);
  resolve_now();
  detach_bindings(chunk);
}

}  // namespace js
}  // namespace prometheus
