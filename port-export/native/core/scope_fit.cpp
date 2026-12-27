#include "scope_fit.hpp"

#include "scope.hpp"

#include <functional>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace prometheus {
namespace js {
namespace {

// Constants of module `be`: a block must hold 2 * kMinRun statements to be considered, a
// statement is only moved when its local lives longer than kLongLife statements, and a run of
// at least kMinRun statements is worth wrapping.
constexpr std::size_t kMinRun = 12;
constexpr std::size_t kLongLife = 24;
constexpr std::size_t kSurveyPasses = 16;

// Visits every node in pre-order (enter, then children), as src/traversal.js walk() does.
template <class F>
void walk(JN& node, F& enter) {
  enter(node);
  for_each_child(node, [&](NP& child) { walk(*child, enter); });
}

// `o` of module be: locals a statement declares.
std::size_t local_count(const JN& statement) {
  if (statement.kind == JK::LocalDeclaration) return statement.names.size();
  if (statement.kind == JK::LocalFunction) return 1;
  return 0;
}

// `p` of module be: bindings a statement declares.
std::vector<Binding*> declared(const JN& statement) {
  if (statement.kind == JK::LocalDeclaration) return statement.bindings;
  if (statement.kind == JK::LocalFunction && statement.binding) return {statement.binding};
  return {};
}

struct ChildBlock {
  JN* body;
  std::size_t extra;  // locals that the child sees on top of the enclosing count
  bool sealed;        // a repeat body: its locals cannot be moved out of the loop
};

// `q` of module be: the nested blocks of a statement, with the hidden locals each one adds.
std::vector<ChildBlock> child_blocks(JN& statement) {
  switch (statement.kind) {
    case JK::Do: return {{statement.a.get(), 0, false}};
    case JK::While: return {{statement.b.get(), 0, false}};
    case JK::Repeat: return {{statement.a.get(), 0, true}};
    case JK::NumericFor: return {{statement.d.get(), 4, false}};
    case JK::GenericFor: return {{statement.a.get(), statement.names.size() + 3, false}};
    case JK::If: {
      std::vector<ChildBlock> out{{statement.b.get(), 0, false}};
      for (auto& clause : statement.elifs) out.push_back({clause.second.get(), 0, false});
      if (statement.els) out.push_back({statement.els.get(), 0, false});
      return out;
    }
    default: return {};
  }
}

struct BlockInfo {
  JN* block;
  std::size_t base;    // locals in scope on entry
  std::size_t direct;  // locals the block declares itself
  bool sealed;
};

// `e` of survey(): records every nested block in post-order and tracks the peak live count.
void survey_block(JN& block, std::size_t base, bool sealed, std::size_t& peak, std::vector<BlockInfo>& blocks) {
  std::size_t live = base;
  std::size_t direct = 0;
  for (auto& statement : block.list) {
    const std::size_t count = local_count(*statement);
    live += count;
    direct += count;
    if (live > peak) peak = live;
    for (const ChildBlock& child : child_blocks(*statement)) {
      survey_block(*child.body, live + child.extra, child.sealed, peak, blocks);
    }
  }
  blocks.push_back({&block, base, direct, sealed});
}

// `t` of module be: the top-level statement index that contains each node.
std::map<const JN*, std::size_t> statement_index(JN& block) {
  std::map<const JN*, std::size_t> out;
  for (std::size_t index = 0; index < block.list.size(); ++index) {
    auto enter = [&](JN& node) { out.emplace(&node, index); };
    walk(*block.list[index], enter);
  }
  return out;
}

// `u` of module be: for each statement that declares locals, the last statement that uses them.
std::map<std::size_t, std::size_t> last_use(JN& block, const std::map<const JN*, std::size_t>& index_of) {
  const long long last = static_cast<long long>(block.list.size()) - 1;
  std::map<std::size_t, std::size_t> out;
  for (std::size_t e = 0; e < block.list.size(); ++e) {
    const auto bindings = declared(*block.list[e]);
    if (bindings.empty()) continue;
    long long g = static_cast<long long>(e);
    for (const Binding* binding : bindings) {
      auto visit = [&](const JN* use) {
        const auto found = index_of.find(use);
        if (found == index_of.end()) g = last;
        else if (static_cast<long long>(found->second) > g) g = static_cast<long long>(found->second);
      };
      for (const JN* use : binding->reads) visit(use);
      for (const JN* use : binding->writes) visit(use);
    }
    out[e] = static_cast<std::size_t>(g);
  }
  return out;
}

// `v` of module be: names that refer to more than one binding inside the block. Such locals are
// never moved, because the rewritten scope could capture the other binding.
std::set<S> ambiguous_names(JN& block) {
  std::map<S, std::set<int>> ids;
  for (auto& statement : block.list) {
    for (const Binding* binding : declared(*statement)) ids[binding->name].insert(binding->id);
  }
  auto enter = [&](JN& node) {
    if (node.kind == JK::Name && node.binding) ids[node.str].insert(node.binding->id);
    if (node.kind == JK::LocalDeclaration) {
      for (const Binding* binding : node.bindings) ids[binding->name].insert(binding->id);
    }
    if (node.kind == JK::LocalFunction && node.binding) ids[node.binding->name].insert(node.binding->id);
    if (node.kind == JK::Function) {
      for (const Binding* binding : node.bindings) ids[binding->name].insert(binding->id);
    }
    if (node.kind == JK::GenericFor) {
      for (const Binding* binding : node.bindings) ids[binding->name].insert(binding->id);
    }
    if (node.kind == JK::NumericFor && node.binding) ids[node.binding->name].insert(node.binding->id);
  };
  walk(block, enter);
  std::set<S> out;
  for (const auto& entry : ids) {
    if (entry.second.size() > 1) out.insert(entry.first);
  }
  return out;
}

// `w` of module be: grows the pinned set backwards so that every local still needed by a later
// pinned statement stays pinned too. Repeats until nothing changes.
std::set<std::size_t> close_pinned(const std::set<std::size_t>& seed, const std::map<std::size_t, std::size_t>& last,
                                   const std::set<std::size_t>& movable, std::size_t count) {
  std::set<std::size_t> pinned = seed;
  for (std::size_t pass = 0; pass < count; ++pass) {
    bool changed = false;
    long long reach = static_cast<long long>(count);
    for (long long g = static_cast<long long>(count) - 1; g >= 0; --g) {
      const auto index = static_cast<std::size_t>(g);
      if (pinned.count(index)) {
        reach = g;
        continue;
      }
      if (movable.count(index)) continue;
      const auto found = last.find(index);
      if (found != last.end() && static_cast<long long>(found->second) >= reach) {
        pinned.insert(index);
        reach = g;
        changed = true;
      }
    }
    if (!changed) break;
  }
  return pinned;
}

// `x` of module be: the runs of statements that can be wrapped in `do ... end`. A run starts after
// a pinned statement and ends where its locals are no longer needed, and it must hold at least
// kMinRun statements and some locals.
std::vector<std::pair<std::size_t, std::size_t>> wrap_runs(JN& block, const std::map<std::size_t, std::size_t>& last,
                                                           const std::set<std::size_t>& pinned,
                                                           const std::set<std::size_t>& movable) {
  const long long count = static_cast<long long>(block.list.size());
  std::vector<std::pair<std::size_t, std::size_t>> runs;
  long long start = 0;
  long long reach = -1;
  std::size_t locals = 0;
  auto close = [&](long long end) {
    if (locals && end > start) runs.emplace_back(static_cast<std::size_t>(start), static_cast<std::size_t>(end));
    start = end + 1;
    reach = end;
    locals = 0;
  };
  for (long long f = 0; f < count; ++f) {
    const auto index = static_cast<std::size_t>(f);
    if (pinned.count(index)) {
      close(f - 1);
      start = f + 1;
      reach = f;
      locals = 0;
      continue;
    }
    if (!movable.count(index)) {
      const auto found = last.find(index);
      if (found != last.end()) {
        if (static_cast<long long>(found->second) > reach) reach = static_cast<long long>(found->second);
        locals += local_count(*block.list[index]);
      }
    }
    if (f >= reach && f - start + 1 >= static_cast<long long>(kMinRun)) close(f);
  }
  close(count - 1);
  return runs;
}

// `y` of module be: moves the long-lived `local` declarations of one block to a single declaration
// at the top, and wraps the statements between their uses in `do ... end`. Returns the number of
// runs wrapped (0 when the block is left alone).
std::size_t split_block(JN& block, std::set<const JN*>& visited) {
  if (visited.count(&block)) return 0;
  visited.insert(&block);
  if (block.list.size() < 2 * kMinRun) return 0;

  const auto index_of = statement_index(block);
  const auto last = last_use(block, index_of);
  if (last.empty()) return 0;
  const auto ambiguous = ambiguous_names(block);

  std::set<std::size_t> movable;
  std::set<std::size_t> pinned;
  for (const auto& entry : last) {
    const std::size_t begin = entry.first;
    const std::size_t end = entry.second;
    if (end - begin <= kLongLife) continue;
    const JN& statement = *block.list[begin];
    bool blocked = statement.kind != JK::LocalDeclaration;
    for (const S& name : statement.names) blocked = blocked || ambiguous.count(name);
    if (blocked) pinned.insert(begin);
    else movable.insert(begin);
  }

  const auto kept = close_pinned(pinned, last, movable, block.list.size());
  for (std::size_t index : kept) movable.erase(index);
  const auto runs = wrap_runs(block, last, kept, movable);
  if (runs.empty()) return 0;

  // Hoisted declarations: one `local` with every moved name, then the initialisers in place.
  std::vector<S> names;
  std::map<std::size_t, NP> initialisers;  // moved statement index -> assignment (null: none)
  for (std::size_t index : movable) {
    JN& statement = *block.list[index];
    for (const S& name : statement.names) names.push_back(name);
    if (statement.list.empty()) {
      initialisers[index] = nullptr;
      continue;
    }
    auto assignment = std::make_unique<JN>(JK::Assignment);
    for (const S& name : statement.names) {
      auto target = std::make_unique<JN>(JK::Name);
      target->str = name;
      assignment->list.push_back(std::move(target));
    }
    for (auto& expression : statement.list) assignment->list2.push_back(std::move(expression));
    statement.list.clear();
    initialisers[index] = std::move(assignment);
  }

  std::vector<NP> out;
  if (!names.empty()) {
    auto declaration = std::make_unique<JN>(JK::LocalDeclaration);
    declaration->names = std::move(names);
    out.push_back(std::move(declaration));
  }
  auto place = [&](std::vector<NP>& into, std::size_t index) {
    if (movable.count(index)) {
      if (initialisers[index]) into.push_back(std::move(initialisers[index]));
      return;
    }
    into.push_back(std::move(block.list[index]));
  };
  std::size_t next = 0;
  for (const auto& run : runs) {
    while (next < run.first) place(out, next++);
    std::vector<NP> wrapped;
    while (next <= run.second) place(wrapped, next++);
    if (!wrapped.empty()) {
      auto inner = std::make_unique<JN>(JK::Block);
      inner->list = std::move(wrapped);
      auto wrapper = std::make_unique<JN>(JK::Do);
      wrapper->a = std::move(inner);
      out.push_back(std::move(wrapper));
    }
  }
  while (next < block.list.size()) place(out, next++);
  block.list = std::move(out);
  return runs.size();
}

// `z` of module be: splits blocks, largest direct declarations first, until every survey peak
// fits the limit. `reresolve` runs after each rewrite, as the reference does.
std::size_t fit_scopes(JN& body, const std::function<void()>& reresolve, std::size_t limit) {
  struct Frame {
    JN* body;
    std::size_t base;  // parameters that are live on entry
  };
  std::vector<Frame> frames{{&body, 0}};
  auto enter = [&](JN& node) {
    if (node.kind == JK::Function) frames.push_back({node.a.get(), node.names.size()});
  };
  walk(body, enter);

  std::set<const JN*> visited;
  std::size_t total = 0;
  for (const Frame& frame : frames) {
    for (std::size_t pass = 0; pass < kSurveyPasses; ++pass) {
      std::size_t peak = frame.base;
      std::vector<BlockInfo> blocks;
      survey_block(*frame.body, frame.base, false, peak, blocks);
      if (peak <= limit) break;
      const BlockInfo* pick = nullptr;
      for (const BlockInfo& info : blocks) {
        if (info.sealed || info.direct == 0 || visited.count(info.block)) continue;
        if (!pick || info.direct > pick->direct) pick = &info;  // first of the largest, as a stable sort
      }
      if (!pick) break;
      JN* target = pick->block;
      const std::size_t moved = split_block(*target, visited);
      if (moved) {
        total += moved;
        reresolve();
      }
    }
  }
  return total;
}

}  // namespace

std::size_t narrow_scopes(JN& chunk) {
  Resolution resolution = resolve(chunk);  // a.resolve() in the reference
  const std::size_t narrowed = fit_scopes(chunk, [&] {
    detach_bindings(chunk);
    resolution = resolve(chunk);  // the reference re-resolves after every rewrite
  }, kScopeLocalLimit);
  detach_bindings(chunk);
  return narrowed;
}

}  // namespace js
}  // namespace prometheus
