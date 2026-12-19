#include "engine.hpp"

#include "beautify.hpp"
#include "builders.hpp"
#include "cleanup.hpp"
#include "detect.hpp"
#include "format.hpp"
#include "lift.hpp"
#include "name10.hpp"
#include "optimize_driver.hpp"
#include "passes.hpp"
#include "proxy.hpp"
#include "scope_fit.hpp"
#include "str_pass.hpp"
#include "vars.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace prometheus {
namespace engine {
namespace {

using js::JK;
using js::JN;
using js::NP;

std::string number(long value) { return std::to_string(value); }

// flow.js writes trace dumps with a latin1 encoder (the sources are ASCII).
std::string latin1(const std::u16string& text) {
  std::string bytes;
  bytes.reserve(text.size());
  for (char16_t unit : text) bytes.push_back(static_cast<char>(unit & 0xFF));
  return bytes;
}

// flow.js q(): run one step with timing, tracing and the warn-on-throw policy.
void run_step(Context& ctx, const std::function<void(Context&)>& body, const std::string& name,
              long pass, long layer, const Options& options) {
  ctx.set_step(name);
  if (std::getenv("PROM_DEBUG")) std::cerr << "[step] " << name << " P" << pass << " L" << layer << "\n";
  if (options.pt) options.pt("start", name, pass, layer);
  const auto started = std::chrono::steady_clock::now();
  try {
    body(ctx);
  } catch (const std::exception& error) {
    if (options.strict) throw;
    ctx.warn(std::string("step failed: ") + error.what());
    if (options.verbose) std::cerr << error.what() << '\n';
  } catch (...) {
    if (options.strict) throw;
    ctx.warn("step failed: unknown error");
    if (options.verbose) std::cerr << "unknown step failure\n";
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - started)
                           .count();
  ctx.bump("time." + name, static_cast<long>(elapsed));
  if (options.pt) options.pt("end", name, pass, layer);
  const char* ptrace_env = std::getenv("PROM_TRACE");  // DEBUG-TEMP
  const std::string trace_dir = options.trace.empty() && ptrace_env ? std::string(ptrace_env) : options.trace;  // DEBUG-TEMP
  if (!trace_dir.empty()) {
    const std::string suffix = (layer > 1 ? ".layer" + number(layer) : std::string()) +
                               (pass > 1 ? ".pass" + number(pass) : std::string());
    std::error_code code;
    std::filesystem::create_directories(trace_dir, code);
    std::ofstream dump(trace_dir + "/" + name + suffix + ".lua", std::ios::binary);
    const std::string bytes = latin1(ctx.source());
    dump.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }
}

// The eleven steps of flow.js STEPS, in reference order.
struct Step {
  const char* name;
  std::function<void(Context&)> run;
};

std::vector<Step> build_steps() {
  std::vector<Step> steps;
  steps.push_back({"01-wrap", [](Context& ctx) {
                     const std::size_t layers = passes::unwrap_layers(ctx.chunk());
                     if (layers) {
                       ctx.note("removed " + number(static_cast<long>(layers)) +
                                    " WrapInFunction layer(s)",
                                static_cast<long>(layers));
                       ctx.bump("unwrap.layers", static_cast<long>(layers));
                     }
                   }});
  steps.push_back({"02-fold", [](Context& ctx) {
                     const std::size_t folded = passes::fold_constants(ctx.chunk());
                     if (folded) {
                       ctx.note("folded " + number(static_cast<long>(folded)) +
                                    " constant expression(s)",
                                static_cast<long>(folded));
                       ctx.bump("fold.count", static_cast<long>(folded));
                     }
                   }});
  steps.push_back({"03-str", [](Context& ctx) {
                     const strpass::PassReport report =
                         strpass::run_pass(ctx.chunk(), [&] { ctx.resolve(); });
                     for (const auto& note : report.notes) ctx.note(note.first, note.second);
                     for (const auto& bump : report.bumps) ctx.bump(bump.first, bump.second);
                   }});
  steps.push_back({"04-lift", [](Context& ctx) { lift::devirtualize(ctx); }});
  steps.push_back({"05-if", [](Context& ctx) {
                     const js::CleanupCounts counts = cleanup_if(ctx.chunk());
                     const long total = static_cast<long>(counts.guards + counts.constants +
                                                          counts.loops + counts.watermarks);
                     if (total) {
                       ctx.note("resolved " + number(static_cast<long>(counts.guards)) +
                                    " integrity guard(s), " + number(static_cast<long>(counts.constants)) +
                                    " constant branch(es), dropped " +
                                    number(static_cast<long>(counts.loops)) + " dead loop(s) and " +
                                    number(static_cast<long>(counts.watermarks)) + " watermark(s)",
                                total);
                     }
                     const std::pair<const char*, long> bumps[] = {
                         {"guards", static_cast<long>(counts.guards)},
                         {"constants", static_cast<long>(counts.constants)},
                         {"loops", static_cast<long>(counts.loops)},
                         {"watermarks", static_cast<long>(counts.watermarks)},
                         {"unreachable", static_cast<long>(counts.unreachable)},
                     };
                     for (const auto& bump : bumps) {
                       if (bump.second) ctx.bump(std::string("guards.") + bump.first, bump.second);
                     }
                   }});
  steps.push_back({"06-proxy", [](Context& ctx) {
                     const proxy::PassReport report =
                         proxy::run_pass(ctx.chunk(), [&] { ctx.resolve(); });
                     for (const auto& note : report.notes) ctx.note(note.first, note.second);
                     for (const auto& bump : report.bumps) ctx.bump(bump.first, bump.second);
                   }});
  steps.push_back({"07-opt", [](Context& ctx) {
                     js::OptimizeStats stats;
                     js::CleanupCounts internal;
                     optimize_chunk(ctx.chunk(), stats, &internal);
                     const long guards_total = static_cast<long>(
                         internal.guards + internal.constants + internal.loops +
                         internal.watermarks);
                     if (guards_total) {
                       ctx.note("resolved " + number(static_cast<long>(internal.guards)) +
                                    " integrity guard(s), " +
                                    number(static_cast<long>(internal.constants)) +
                                    " constant branch(es), dropped " +
                                    number(static_cast<long>(internal.loops)) +
                                    " dead loop(s) and " +
                                    number(static_cast<long>(internal.watermarks)) +
                                    " watermark(s)",
                                guards_total);
                     }
                     const std::pair<const char*, long> guard_bumps[] = {
                         {"guards", static_cast<long>(internal.guards)},
                         {"constants", static_cast<long>(internal.constants)},
                         {"loops", static_cast<long>(internal.loops)},
                         {"watermarks", static_cast<long>(internal.watermarks)},
                         {"unreachable", static_cast<long>(internal.unreachable)},
                     };
                     for (const auto& bump : guard_bumps) {
                       if (bump.second) ctx.bump(std::string("guards.") + bump.first, bump.second);
                     }
                     const long total = static_cast<long>(
                         stats.eliminated + stats.merged + stats.parens + stats.idioms +
                         stats.propagated + stats.loops + stats.globals + stats.stores +
                         stats.decided + stats.unwanted);
                     if (total) {
                       ctx.note("removed " + number(static_cast<long>(stats.eliminated + stats.stores)) +
                                    " dead write(s), " + number(static_cast<long>(stats.unwanted)) +
                                    " unwanted statement(s), merged " +
                                    number(static_cast<long>(stats.merged)) +
                                    " declaration(s), rebuilt " + number(static_cast<long>(stats.idioms)) +
                                    " idiom(s)",
                                total);
                     }
                     const std::pair<const char*, long> bumps[] = {
                         {"eliminated", static_cast<long>(stats.eliminated)},
                         {"merged", static_cast<long>(stats.merged)},
                         {"parens", static_cast<long>(stats.parens)},
                         {"idioms", static_cast<long>(stats.idioms)},
                         {"propagated", static_cast<long>(stats.propagated)},
                         {"loops", static_cast<long>(stats.loops)},
                         {"globals", static_cast<long>(stats.globals)},
                         {"stores", static_cast<long>(stats.stores)},
                         {"decided", static_cast<long>(stats.decided)},
                         {"unwanted", static_cast<long>(stats.unwanted)},
                     };
                     for (const auto& bump : bumps) {
                       if (bump.second) ctx.bump(std::string("simplify.") + bump.first, bump.second);
                     }
                   }});
  steps.push_back({"08-vars", [](Context& ctx) {
                     const js::RenameCounts counts = rename_locals(ctx.chunk());
                     if (counts.bindings) {
                       ctx.note("renamed " + number(static_cast<long>(counts.bindings)) +
                                    " local(s)",
                                static_cast<long>(counts.bindings));
                       ctx.bump("rename.bindings", static_cast<long>(counts.bindings));
                       ctx.bump("rename.mentions", static_cast<long>(counts.mentions));
                     }
                   }});
  steps.push_back({"09-fmt", [](Context& ctx) {
                     std::vector<std::size_t> per_pass;
                     const std::size_t total = beautify(ctx.chunk(), &per_pass);
                     const std::vector<std::string>& keys = js::beautify_pass_keys();
                     std::size_t pass_total = 0;
                     std::map<std::string, std::size_t> counts;
                     for (std::size_t i = 0; i < per_pass.size(); ++i) {
                       pass_total += per_pass[i];
                       counts[keys[i]] += per_pass[i];
                     }
                     (void)total;
                     if (pass_total) {
                       ctx.note("put back " +
                                    number(static_cast<long>(counts["copies"] +
                                                              counts["temporaries"])) +
                                    " value(s), " +
                                    number(static_cast<long>(counts["declarations"] +
                                                              counts["filled"])) +
                                    " declaration(s), " +
                                    number(static_cast<long>(counts["named"] + counts["functions"] +
                                                              counts["assigned"] +
                                                              counts["methods"])) +
                                    " function form(s)",
                                static_cast<long>(pass_total));
                     }
                     for (const auto& entry : counts) {
                       if (entry.second) {
                         ctx.bump("beautify." + entry.first, static_cast<long>(entry.second));
                       }
                     }
                   }});
  steps.push_back({"10-name", [](Context& ctx) { name10::run(ctx); }});
  steps.push_back({"11-scope", [](Context& ctx) {
                     const std::size_t narrowed = narrow_scopes(ctx.chunk());
                     if (narrowed) {
                       ctx.note("narrowed " + number(static_cast<long>(narrowed)) +
                                    " scope(s) to fit the local limit",
                                static_cast<long>(narrowed));
                       ctx.bump("scope.narrowed", static_cast<long>(narrowed));
                     }
                   }});
  return steps;
}

bool is_final(const std::string& name) {
  return name == "08-vars" || name == "09-fmt" || name == "10-name" || name == "11-scope";
}

bool is_deep(const std::string& name) {
  return name == "03-str" || name == "06-proxy" || name == "07-opt";
}

// flow.js s(): the deep sub-loop (passes 2..4) after 07-opt inside each layer.
void run_deep(Context& ctx, const std::vector<const Step*>& deep, const Options& options,
              long layer) {
  static const std::set<std::string> notifies = {"03-str", "06-proxy"};
  for (long sub = 2; sub <= 4; ++sub) {
    const std::size_t before = ctx.notes().size();
    bool grew = false;
    for (const Step* step : deep) {
      const std::size_t step_before = ctx.notes().size();
      run_step(ctx, step->run, step->name, sub, layer, options);
      if (notifies.count(step->name) && ctx.notes().size() > step_before) grew = true;
    }
    if (ctx.notes().size() == before || !grew) return;
  }
}

// flow.js t(): stack another layer while the chunk is still wrapped or still detects a VM.
bool continue_layer(Context& ctx) {
  if (has_wrapper(ctx.chunk())) return true;
  ctx.resolve();
  try {
    detect::Result result = detect::detect(ctx.chunk());
    return !result.instances.empty();
  } catch (...) {
    return false;
  }
}

}  // namespace

void Context::note(std::string message, long count) {
  notes_.push_back(Note{step_, std::move(message), count});
}

void Context::warn(std::string message) {
  warnings_.push_back(Warning{step_, std::move(message)});
}

void Context::bump(const std::string& key, long amount) { stats_[key] += amount; }

long Context::stat(const std::string& key) const {
  const auto found = stats_.find(key);
  return found == stats_.end() ? 0 : found->second;
}

void Context::resolve() {
  js::detach_bindings(chunk_);
  resolutions_.push_back(js::resolve(chunk_));
}

std::u16string Context::source() const { return unparse_block(chunk_); }

bool has_wrapper(const JN& block) {
  if (block.list.empty()) return false;
  const JN* last = block.list.back().get();
  if (last->kind != JK::Return || last->list.size() != 1) return false;
  const JN* call = js::unparen(last->list[0].get());
  if (!call || call->kind != JK::Call || call->list.size() != 1) return false;
  if (js::unparen(call->list[0].get())->kind != JK::Vararg) return false;
  const JN* fn = js::unparen(call->a.get());
  return fn && fn->kind == JK::Function && fn->w && fn->names.empty();
}

Context run(JN block, const Options& options) {
  Context ctx(std::move(block));
  static const std::vector<Step> all = build_steps();
  std::vector<const Step*> main;
  std::vector<const Step*> final_steps;
  for (const Step& step : all) {
    if (!options.only.empty() && !options.only.count(step.name)) continue;
    if (options.skip.count(step.name)) continue;
    if (is_final(step.name)) final_steps.push_back(&step);
    else main.push_back(&step);
  }
  std::vector<const Step*> deep;
  for (const Step* step : main) {
    if (is_deep(step->name)) deep.push_back(step);
  }
  long deep_index = -1;
  for (std::size_t i = 0; i < main.size(); ++i) {
    if (is_deep(main[i]->name)) deep_index = static_cast<long>(i);
  }
  for (long layer = 1; layer <= 8 && !main.empty(); ++layer) {
    const std::size_t before = ctx.notes().size();
    for (std::size_t i = 0; i < main.size(); ++i) {
      run_step(ctx, main[i]->run, main[i]->name, 1, layer, options);
      if (static_cast<long>(i) == deep_index && !deep.empty()) {
        run_deep(ctx, deep, options, layer);
      }
    }
    if (ctx.notes().size() == before || !continue_layer(ctx)) break;
    ctx.bump("layers.stacked");
  }
  for (const Step* step : final_steps) {
    run_step(ctx, step->run, step->name, 1, 1, options);
  }
  ctx.set_step("");
  return ctx;
}

}  // namespace engine
}  // namespace prometheus
