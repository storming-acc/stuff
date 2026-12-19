// Test driver for the recovery passes: `pass_cli <pass>` reads UTF-8 Lua from stdin.
// Output: first line `count <n>` (the pass counter), then the pass result printed
// with the JavaScript-compatible unparser. Passes: unwrap (01-wrap), fold (02-fold), resolve, cleanup_if (05-if), rename_vars (08-vars), scope (11-scope).
#include "../core/cleanup.hpp"
#include "../core/vars.hpp"
#include "../core/passes.hpp"
#include "../core/parser.hpp"
#include "../core/scope.hpp"
#include "../core/scope_fit.hpp"
#include "../core/positions.hpp"
#include "../core/purity.hpp"
#include "../core/simplify.hpp"
#include "../core/named.hpp"
#include "../core/predicates.hpp"
#include "../core/services.hpp"
#include "../core/copies.hpp"
#include "../core/temporaries.hpp"
#include "../core/declarations.hpp"
#include "../core/fill.hpp"
#include "../core/pushed.hpp"
#include "../core/moved.hpp"
#include "../core/tuples.hpp"
#include "../core/husks.hpp"
#include "../core/functions.hpp"
#include "../core/methods.hpp"
#include "../core/iterators.hpp"
#include "../core/callbacks.hpp"
#include "../core/unwanted.hpp"
#include "../core/idioms.hpp"
#include "../core/beautify.hpp"
#include "../core/propagate.hpp"
#include "../core/decide.hpp"
#include "../core/stores.hpp"
#include "../core/optimize_driver.hpp"
#include "../core/exits.hpp"
#include "../core/effects.hpp"
#include "utf_io.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <vector>
#include <iostream>
#include <iterator>
#include <string>

namespace {
using utf_io::decode;
using utf_io::encode;

// The JavaScript Kind name of the nodes a binding can be declared by (the resolve signature).
const char* kind_name(prometheus::js::JK kind) {
  switch (kind) {
    case prometheus::js::JK::LocalDeclaration: return "LocalDeclaration";
    case prometheus::js::JK::LocalFunction: return "LocalFunction";
    case prometheus::js::JK::NumericFor: return "NumericFor";
    case prometheus::js::JK::GenericFor: return "GenericFor";
    case prometheus::js::JK::Function: return "Function";
    default: return "other";
  }
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) { std::cerr << "usage: pass_cli unwrap\n"; return 2; }
  const std::string op = argv[1];
  const std::string bytes((std::istreambuf_iterator<char>(std::cin)), {});
  const auto source = decode(bytes);
  prometheus::ParseResult parsed;
  try {
    parsed = prometheus::parse(source);
  } catch (const std::exception& error) {
    std::cerr << "parse error: " << error.what() << "\n";
    return 3;
  }
  auto block = prometheus::lower_chunk(*parsed.root);
  if (op == "predicates") {
    // Signature of the shared 09-fmt predicates (src/flow.js module as), compared with the
    // JavaScript module by the gate. Needs resolved bindings, so the chunk is resolved first.
    const auto resolution = prometheus::js::resolve(*block);
    const prometheus::js::Positions layout(*block);
    std::string out;
    std::vector<const prometheus::js::JN*> names;
    std::size_t count = 0;
    for (const auto* node : layout.nodes()) {
      out += std::string("Q ") + (prometheus::js::quiet(node) ? "1" : "0") + "\n";
      count += 1;
      if (node->kind == prometheus::js::JK::Name && names.size() < 24) names.push_back(node);
    }
    for (const auto& entry : prometheus::js::declaration_counts(*block)) {
      out += "G " + encode(entry.first) + " " + std::to_string(entry.second) + " "
        + (prometheus::js::unshadowed({{entry.first, entry.second}}, entry.first) ? "1" : "0") + "\n";
    }
    for (std::size_t i = 0; i < block->list.size(); ++i) {
      prometheus::js::JN& statement = *block->list[i];
      const std::string index = std::to_string(i);
      std::vector<std::size_t> read;
      for (const auto* binding : prometheus::js::names_read(statement)) read.push_back(static_cast<std::size_t>(binding->id));
      std::sort(read.begin(), read.end());
      out += "P " + index;
      for (std::size_t id : read) out += " " + std::to_string(id);
      out += "\n";
      for (std::size_t n = 0; n < names.size(); ++n) {
        out += "D " + index + " " + std::to_string(n) + " "
          + (prometheus::js::quiet_before(statement, names[n]) ? "1" : "0") + "\n";
      }
      if (const auto assigned = prometheus::js::single_assignment(&statement)) {
        out += "J " + index + " " + std::to_string(assigned->target->binding->id) + "\n";
      } else {
        out += "J " + index + " -\n";
      }
      if (const auto local = prometheus::js::single_local(&statement)) {
        out += "S " + index + " " + std::to_string(local->binding->id) + " " + encode(local->name) + "\n";
      } else {
        out += "S " + index + " -\n";
      }
      out += "Z " + index + " " + (prometheus::js::empty_do(&statement) ? "1" : "0") + "\n";
    }
    const std::string header = "count " + std::to_string(count) + "\n";
    std::fwrite(header.data(), 1, header.size(), stdout);
    std::fwrite(out.data(), 1, out.size(), stdout);
    return 0;
  }
  if (op == "purity") {
    // Queries of the 07-opt facts (src/flow.js module ak) for every recorded node, in a fixed order
    // per node, so the stateful memo and cell caches evolve the same way in both implementations.
    // Needs resolved bindings; the chunk is resolved first.
    const auto resolution = prometheus::js::resolve(*block);  // owns the bindings
    prometheus::js::Facts facts(*block);
    const prometheus::js::Positions layout(*block);
    auto ids_of = [](const std::set<const prometheus::js::Binding*>& cells) {
      std::vector<int> ids;
      for (const auto* binding : cells) ids.push_back(binding->id);
      std::sort(ids.begin(), ids.end());
      std::string text = std::to_string(ids.size());
      for (int id : ids) text += " " + std::to_string(id);
      return text;
    };
    std::string out;
    std::size_t count = 0;
    for (const auto* node : layout.nodes()) {
      auto* mutable_node = const_cast<prometheus::js::JN*>(node);
      const std::string index = std::to_string(count);
      out += "N " + index + " " + (facts.pure_value(mutable_node) ? "1" : "0") + "\n";
      out += "Q " + index + " " + (prometheus::js::expression_quiet(mutable_node, facts) ? "1" : "0") + "\n";
      out += "E " + index + " " + (prometheus::js::expression_pure(mutable_node, facts) ? "1" : "0") + "\n";
      out += "S " + index + " " + (prometheus::js::call_stable(mutable_node, facts) ? "1" : "0") + "\n";
      out += "D " + index + " " + (prometheus::js::sealed_function(mutable_node, facts) ? "1" : "0") + "\n";
      const auto chain = prometheus::js::alias_chain(mutable_node, facts);
      out += "A " + index;
      for (const auto* binding : chain) out += " " + std::to_string(binding->id);
      out += "\n";
      const auto quiet = prometheus::js::quiet_cells(mutable_node, facts);
      out += "F " + index + " " + (quiet ? ids_of(*quiet) : std::string("-")) + "\n";
      const auto target = prometheus::js::target_cells(mutable_node, facts);
      out += "I " + index + " " + (target ? ids_of(*target) : std::string("-")) + "\n";
      count += 1;
    }
    const std::string header = "count " + std::to_string(count) + "\n";
    std::fwrite(header.data(), 1, header.size(), stdout);
    std::fwrite(out.data(), 1, out.size(), stdout);
    return 0;
  }
  if (op == "positions") {
    // Signature of the statement layout (Positions::precedes over every ordered Name pair),
    // compared with the JavaScript Positions class by the gate.
    const prometheus::js::Positions layout(*block);
    std::vector<const prometheus::js::JN*> names;
    for (const auto* node : layout.nodes()) {
      if (node->kind == prometheus::js::JK::Name) names.push_back(node);
    }
    std::size_t truths = 0;
    std::uint32_t hash = 2166136261u;
    for (const auto* a : names) {
      for (const auto* b : names) {
        const bool bit = layout.precedes(a, b);
        truths += bit ? 1 : 0;
        hash = (hash ^ (bit ? '1' : '0')) * 16777619u;
      }
    }
    const std::string out = "count " + std::to_string(truths) + "\nhash " + std::to_string(hash) + "\n";
    std::fwrite(out.data(), 1, out.size(), stdout);
    return 0;
  }
  if (op == "resolve") {
    // Signature of the scope resolver, compared with the JavaScript resolver by the gate.
    const auto resolution = prometheus::js::resolve(*block);
    std::string out = "count " + std::to_string(resolution.bindings.size()) + "\n";
    for (const auto& binding : resolution.bindings) {
      const char* kind = binding->kind == prometheus::js::Binding::Kind::Global ? "global"
        : binding->kind == prometheus::js::Binding::Kind::Param ? "param" : "local";
      // declaration: the JavaScript kind of the declaring node ("-" for globals); init: 1 when the
      // binding has an initializer statement.
      const char* declared = binding->declaration ? kind_name(binding->declaration->kind) : "-";
      out += "B " + std::to_string(binding->id) + " " + utf_io::encode(binding->name) + " " + kind + " "
        + std::to_string(binding->level) + " " + std::to_string(binding->reads.size()) + " "
        + std::to_string(binding->writes.size()) + " " + (binding->captured ? "1" : "0") + " "
        + declared + " " + (binding->initializer ? "1" : "0") + "\n";
    }
    std::vector<const prometheus::js::JN*> stack{block.get()};
    // Pre-order walk, matching src/traversal.js walk().
    std::function<void(const prometheus::js::JN&)> visit = [&](const prometheus::js::JN& node) {
      if (node.kind == prometheus::js::JK::Name) {
        out += "N " + std::to_string(node.binding ? node.binding->id : 0) + "\n";
      }
      prometheus::js::for_each_child(const_cast<prometheus::js::JN&>(node), [&](prometheus::js::NP& child) { visit(*child); });
    };
    visit(*block);
    std::fwrite(out.data(), 1, out.size(), stdout);
    return 0;
  }
  // The header holds the pass counters: one number for most passes, `bindings mentions` for rename_vars.
  std::string counts;
  if (op == "unwrap") counts = std::to_string(prometheus::passes::unwrap_layers(*block));
  else if (op == "fold") counts = std::to_string(prometheus::passes::fold_constants(*block));
  else if (op == "cleanup_if") {
    const auto c = prometheus::js::cleanup_if(*block);
    counts = std::to_string(c.guards + c.constants + c.loops + c.watermarks + c.unreachable);
  } else if (op == "rename_vars") {
    const auto r = prometheus::js::rename_locals(*block);
    counts = std::to_string(r.bindings) + " " + std::to_string(r.mentions);
  } else if (op == "copies") {
    // 09-fmt `copies`: the driver resolves the chunk first; the bindings are detached after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::propagate_copies(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "temporaries") {
    // 09-fmt `temporaries`: the driver resolves the chunk first; the bindings are detached after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::temporaries(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "declarations") {
    // 09-fmt `declarations`: the driver resolves the chunk first; the bindings are detached after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::sink_declarations(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "filled") {
    // 09-fmt `filled`: the driver resolves the chunk first; the bindings are detached after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::fill_declarations(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "pushed") {
    // 09-fmt `pushed`: the driver resolves the chunk first; the bindings are detached after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::push_declarations(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "moved") {
    // 09-fmt `moved`: the driver resolves the chunk first; the bindings are detached after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::slide_declarations(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "tuples") {
    // 09-fmt `tuples`: the driver resolves the chunk first; the bindings are detached after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::unpack_tuples(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "husks") {
    // 09-fmt `husks`: its input comes from the sub-passes before it. The op runs `filled` first,
    // which is the pass that leaves husks behind (empty `local` statements); the chunk is resolved
    // for `filled` and detached after.
    const auto resolution = prometheus::js::resolve(*block);
    prometheus::js::fill_declarations(*block);
    counts = std::to_string(prometheus::js::drop_husks(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "recursions") {
    // 09-fmt `recursions`: the driver resolves the chunk first; the bindings are detached after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::recursive_functions(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "functions") {
    // 09-fmt `functions`: the driver resolves the chunk first; the bindings are detached after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::named_function_statements(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "assigned") {
    // 09-fmt `assigned`: the driver resolves the chunk first; the bindings are detached after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::assign_function_statements(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "methods") {
    // 09-fmt `methods`: the driver resolves the chunk first; the bindings are detached after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::method_functions(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "iterators") {
    // 09-fmt `iterators`: the driver resolves the chunk first; the bindings are detached after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::iterator_loops(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "tests") {
    // 09-fmt `tests`: the driver resolves the chunk first; the bindings are detached after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::negated_loop_tests(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "effects") {
    // Transitive reads, writes and free reads of every function (src/flow.js modules w and z), by
    // binding id. Compared by the gate with the JavaScript Writes class.
    const auto resolution = prometheus::js::resolve(*block);
    const prometheus::js::Positions layout(*block);
    prometheus::js::Writes writes(*block, nullptr);
    auto ids_of = [](const prometheus::js::BindingSet& set) {
      std::vector<int> ids;
      for (const auto* binding : set) ids.push_back(binding->id);
      std::sort(ids.begin(), ids.end());
      std::string text;
      for (int id : ids) text += " " + std::to_string(id);
      return text;
    };
    std::string out;
    std::size_t functions = 0;
    for (const auto* node : layout.nodes()) {
      if (node->kind != prometheus::js::JK::Function) continue;
      const auto& effects = writes.effects(node);
      out += "F " + std::to_string(functions) + " R" + ids_of(effects.reads) + "\n";
      out += "F " + std::to_string(functions) + " W" + ids_of(effects.writes) + "\n";
      out += "F " + std::to_string(functions) + " X" + ids_of(writes.free_reads(node)) + "\n";
      functions += 1;
    }
    // src/flow.js `of`: writes of each top-level statement (nested functions skipped) plus the
    // writes of the functions its read bindings carry.
    for (std::size_t i = 0; i < block->list.size(); ++i) {
      const auto reads = prometheus::js::collect_reads(*block->list[i]);
      out += "S " + std::to_string(i) + " W" + ids_of(writes.writes_of_node(*block->list[i], reads)) + "\n";
    }
    const std::string header = "count " + std::to_string(functions) + "\n";
    std::fwrite(header.data(), 1, header.size(), stdout);
    std::fwrite(out.data(), 1, out.size(), stdout);
    return 0;
  } else if (op == "callbacks") {
    // 09-fmt `callbacks`: the driver resolves the chunk first; the bindings are detached after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::inline_callbacks(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "opt_fold") {
    // 07-opt's call of 02-fold `ar` with the 07-opt operator sets (no resolution needed).
    counts = std::to_string(prometheus::passes::fold_optimizer(*block));
  } else if (op == "opt_nil_stores") {
    // 07-opt `Ts` (src/flow.js module al): resolve first, drop the nil stores, detach the bindings.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::drop_nil_stores(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "opt_driver") {
    // 07-opt driver `au.run` (src/flow.js 9989–10042): the whole round loop, the loop pass and the
    // final resolve. The counts are the ten `simplify.*` stats in the reference's key order.
    prometheus::js::OptimizeStats stats;
    prometheus::js::optimize_chunk(*block, stats);
    counts = std::to_string(stats.eliminated) + " " + std::to_string(stats.merged) + " " +
             std::to_string(stats.parens) + " " + std::to_string(stats.idioms) + " " +
             std::to_string(stats.propagated) + " " + std::to_string(stats.loops) + " " +
             std::to_string(stats.globals) + " " + std::to_string(stats.stores) + " " +
             std::to_string(stats.decided) + " " + std::to_string(stats.unwanted);
  } else if (op == "opt_dead_stores") {
    // 07-opt `Os` (src/flow.js module al, `v`): resolve first, drop the dead stores, detach after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::dead_stores(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "opt_discharge") {
    // 07-opt `discharge` (src/flow.js module al, `ac`): resolve first, rewrite the unread call
    // assignments to call statements, detach the bindings after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::discharge_calls(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "opt_decide") {
    // 07-opt `decided` (src/flow.js module ap, `ae`): resolve first, build the purity facts over the
    // resolved chunk, then detach the bindings after.
    const auto resolution = prometheus::js::resolve(*block);
    prometheus::js::Facts facts(*block);
    counts = std::to_string(prometheus::js::decide_logic(*block, facts));
    prometheus::js::detach_bindings(*block);
  } else if (op == "opt_propagate") {
    // 07-opt `propagated` (src/flow.js module ap, `ar`): the driver resolves the chunk first.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::propagate_literals(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "beautify") {
    // 09-fmt driver (src/flow.js module bb, `run`): the driver owns the resolution; it re-resolves
    // after each change and detaches the bindings itself.
    counts = std::to_string(prometheus::js::beautify(*block));
  } else if (op == "idioms") {
    // 09-fmt `idioms` (src/flow.js module aj, `run` = bh): resolve first, detach after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::run_idioms(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "unwanted") {
    // 09-fmt `unwanted` (src/flow.js module ao, `dt`): resolve first, build the facts over the
    // resolved chunk (as the driver does), then detach the bindings after.
    const auto resolution = prometheus::js::resolve(*block);
    prometheus::js::Facts facts(*block);
    counts = std::to_string(prometheus::js::remove_unwanted(*block, facts));
    prometheus::js::detach_bindings(*block);
  } else if (op == "returns") {
    // 09-fmt `returns` (src/flow.js module ax): the driver resolves the chunk first; detach after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::drop_trailing_returns(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "otherwise") {
    // 09-fmt `otherwise` (src/flow.js module ax): the driver resolves the chunk first; detach after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::drop_empty_else(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "guards") {
    // 09-fmt `guards` (src/flow.js module ax): the driver resolves the chunk first; detach after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::guard_else_blocks(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "branches") {
    // 09-fmt `branches` (src/flow.js module ax): the driver resolves the chunk first; detach after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::flatten_else_if(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "parens") {
    // 09-fmt `parens` (src/flow.js module ax): the driver resolves the chunk first; detach after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::unwrap_parens(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "blocks") {
    // 09-fmt `blocks` (src/flow.js module ax): the driver resolves the chunk first; detach after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::flatten_do_blocks(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "services") {
    // 09-fmt `services`: resolved chunk in, detached chunk out (the driver resolves first).
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::gather_services(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "named") {
    // 09-fmt `named`: the driver runs it on a resolved chunk, so resolve first and detach after.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::hoist_named_functions(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "eliminate") {
    // 07-opt `eliminate` (ap.am): needs resolved bindings and the purity facts of the chunk.
    const auto resolution = prometheus::js::resolve(*block);
    prometheus::js::Facts facts(*block);
    std::size_t eliminated = 0;
    counts = std::to_string(prometheus::js::eliminate_statements(*block, facts, eliminated));
    prometheus::js::detach_bindings(*block);
  } else if (op == "merge") {
    // 07-opt `merge` (ap.Bs): the chunk is resolved first, as the driver does.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::merge_declarations(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "opt_parens") {
    // 07-opt `ht` (ap.ht).
    counts = std::to_string(prometheus::js::unwrap_plain_parens(*block));
  } else if (op == "opt_loops") {
    // 07-opt `at` (ap.at), exported to the gate as `__loops`.
    counts = std::to_string(prometheus::js::drop_unit_steps(*block));
  } else if (op == "opt_globals") {
    // 07-opt `as` (ap.as), exported to the gate as `__globals`. Needs resolved bindings.
    const auto resolution = prometheus::js::resolve(*block);
    counts = std::to_string(prometheus::js::rewrite_env_globals(*block));
    prometheus::js::detach_bindings(*block);
  } else if (op == "scope") {
    counts = std::to_string(prometheus::js::narrow_scopes(*block));
  } else { std::cerr << "unknown pass\n"; return 2; }
  const std::string header = "count " + counts + "\n";
  const auto text = encode(prometheus::unparse_block(*block));
  std::fwrite(header.data(), 1, header.size(), stdout);
  std::fwrite(text.data(), 1, text.size(), stdout);
  return 0;
}
