// Port of src/flow.js block-plan.js and module ah (the lifter `tn`), plus module am (the 04-lift
// step). lift_ir.cpp provides the IR, CFG partition and structurer.

#include "lift.hpp"

#include "builders.hpp"
#include "cleanup.hpp"
#include "detect.hpp"
#include "engine.hpp"
#include "idioms.hpp"
#include "passes.hpp"
#include "str_pass.hpp"
#include "stores.hpp"

#include <algorithm>
#include <fstream>
#include <cstdlib>
#include <execinfo.h>
#include <cstdio>
#define LIFT_DBG(msg) do { if (std::getenv("PROM_DEBUG")) std::cerr << "[tn] " << msg << "\n"; } while (0)

#include <iostream>
#include <functional>
#include <set>
#include <string>

namespace prometheus {
namespace lift {

using js::Binding;
using js::JN;
using js::JK;
using js::NP;
using js::S;

namespace {

// ASCII-only JSON helpers for warning details (flow.js JSON.stringify shapes).
std::string jnum(long n) { return std::to_string(n); }

// flow.js unparen over terms.
const Term* up(const Term* t) {
  const Term* n = t;
  while (n && n->kind == JK::Paren) n = n->a.get();
  return n;
}

// flow.js detect de() over terms.
const Binding* de(const Term* t) {
  const Term* n = up(t);
  if (!n || n->kind != JK::Name) return nullptr;
  return n->binding;
}

JN* up(JN* n) { return js::unparen(n); }

// flow.js ac.Yr over terms: the tree contains a call.
bool has_call(const Term* t) {
  if (!t || t->k != Term::K::Node) return false;
  if (t->kind == JK::Call || t->kind == JK::MethodCall) return true;
  if (t->a && has_call(t->a.get())) return true;
  if (t->b && has_call(t->b.get())) return true;
  for (const auto& child : t->list)
    if (has_call(&child)) return true;
  for (const auto& key : t->list2)
    if (has_call(&key)) return true;
  return false;
}

// flow.js ai: an "alloc:"/"param:" cell token.
bool is_cell_token(const std::string& token) {
  return token.rfind("alloc:", 0) == 0 || token.rfind("param:", 0) == 0;
}

// flow.js ak: walk every term of a region's statements (stopping at Ref/Live).
template <class F>
void walk_region_terms(const std::vector<Block*>& blocks, F&& visit) {
  for (Block* block : blocks) {
    for (IRStmt& stmt : block->statements) {
      for (auto& expr : stmt.exprs)
        if (expr) walk_term(*expr, [&](Term& t) { visit(block, stmt, t); });
      for (Target& target : stmt.targets)
        if (target.node) walk_term(*target.node, [&](Term& t) { visit(block, stmt, t); });
    }
  }
}

// flow.js ar/ut: flatten a chain of single-element tables / unpack() into its items.
// `out` receives pointers into the original tree (Terms are move-only).
bool unpack_list(const Term* term, std::vector<const Term*>& out) {
  const Term* t = up(term);
  if (!t) return false;
  if (t->kind == JK::Table) {
    for (size_t i = 0; i < t->keyed.size(); ++i)
      if (t->keyed[i]) return false;
    if (t->list.empty()) return false;
    if (t->list.size() == 1) {
      std::vector<const Term*> inner;
      if (unpack_list(&t->list[0], inner)) {
        out.insert(out.end(), inner.begin(), inner.end());
        return true;
      }
    }
    for (const Term& item : t->list) out.push_back(&item);
    return true;
  }
  if (t->kind == JK::Call && t->a && t->a->kind == JK::Name && t->a->str == u"unpack" &&
      t->list.size() == 1) {
    return unpack_list(&t->list[0], out);
  }
  return false;
}

// flow.js ar over a rendered JN expression: flatten single-element tables / unpack().
bool unpack_jn(JN* node, std::vector<NP>& out) {
  if (!node) return false;
  if (node->kind == JK::Paren) return unpack_jn(node->a.get(), out);
  if (node->kind == JK::Table) {
    for (auto& e : node->list)
      if (e->ekey) return false;
    // flow.js ar: an empty item list is still a (truthy) result.
    if (node->list.size() == 1) {
      JN* single = node->list[0]->b.get();
      if (single && (single->kind == JK::Call || single->kind == JK::Paren ||
                     single->kind == JK::Table)) {
        std::vector<NP> inner;
        if (unpack_jn(single, inner)) {
          for (NP& n : inner) out.push_back(std::move(n));
          return true;
        }
      }
    }
    // flow.js ar: the item list is a.map(entry => entry.value), not the entries themselves.
    for (auto& e : node->list) out.push_back(std::move(e->b));
    node->list.clear();
    return true;
  }
  if (node->kind == JK::Call && node->a && node->a->kind == JK::Name &&
      node->a->str == u"unpack" && node->list.size() == 1) {
    return unpack_jn(node->list[0].get(), out);
  }
  return false;
}

// flow.js as: the "not" wrapper around a condition.
NP wrap_not(NP condition, bool negate) {
  if (!negate) return condition;
  // flow.js as: a `not` wrapper is removed rather than doubled.
  JN* raw = condition.get();
  if (raw && raw->kind == JK::Unary && raw->str == u"not" && raw->a) return std::move(raw->a);
  return js::make_unary(u"not", std::move(condition));
}

// flow.js ah.ah: drop trailing Continue statements and empty trailing if-chains.
void trim_trailing(std::vector<NP>& statements) {
  auto is_continue = [](const NP& s) { return s && s->kind == JK::Continue; };
  while (!statements.empty() && is_continue(statements.back())) statements.pop_back();
  if (statements.empty()) return;
  NP& last = statements.back();
  if (!last || last->kind != JK::If || !last->els) return;
  trim_trailing(last->b->list);
  for (auto& clause : last->elifs) trim_trailing(clause.second->list);
  trim_trailing(last->els->list);
  if (last->els->list.empty()) last->els.reset();
}

// flow.js af: replace `unpack(t)` with the flattened table items inside a lifted body.
NP flatten_unpacks(NP body) {
  if (std::getenv("PROM_DEBUG")) {
    long count = 0; long maxd = 0;
    std::function<void(JN&, long)> probe = [&](JN& n, long d) {
      if (++count > 2000000) return;
      if (d > maxd) maxd = d;
      js::for_each_child(n, [&](NP& c) { if (c && count <= 2000000) probe(*c, d + 1); });
    };
    probe(*body, 0);
    std::cerr << "[flat] nodes=" << count << " maxdepth=" << maxd << "\n";
  }
  auto replace = [](NP& slot) {
    if (!slot || slot->kind != JK::Call) return;
    JN* call = slot.get();
    if (!call->a || call->a->kind != JK::Name || call->a->str != u"unpack" ||
        call->list.size() != 1)
      return;
    JN* arg = call->list[0].get();
    if (!arg) return;
    if (arg->kind == JK::Paren) arg = js::unparen(arg);
    if (arg->kind != JK::Table) return;
    std::vector<JN*> items;
    for (auto& e : arg->list) {
      if (e->ekey) return;  // keyed entries are not a plain item list
      items.push_back(e->b.get());
    }
    if (items.size() == 1) {
      // single-element chains recurse through ar()
      JN* single = items[0];
      if (single->kind == JK::Call && single->a && single->a->kind == JK::Name &&
          single->a->str == u"unpack" && single->list.size() == 1) {
        JN* inner = single->list[0].get();
        if (inner && js::unparen(inner)->kind == JK::Table) {
          slot = clone_jn(*js::unparen(inner));
          return;
        }
        return;
      }
      slot = clone_jn(*single);
      return;
    }
    // Multi-item chains are rebuilt as a table? flow.js ar returns the item list and
    // ys.returns() rebuilds them; at statement level flow only rewrites the single case.
    return;
  };
  js::transform(body, replace);
  return body;
}

// ---------------------------------------------------------------------------------------------
// block-plan.js
// ---------------------------------------------------------------------------------------------

}  // namespace

Planner::Plan Planner::plan(const std::set<const Target*>& forced) const {
  Plan out;
  const std::vector<IRStmt>& stmts = block->statements;
  const long len = static_cast<long>(stmts.size());
  std::map<const Target*, long> counts;
  std::map<const Target*, long> host;
  std::map<std::string, long> next_write;

  auto use = [&](const std::vector<const Term*>& refs, long index) {
    for (const Term* tp : refs) {
      if (!tp || tp->k != Term::K::Ref) continue;
      if (tp->index < 0 || tp->index >= len) continue;
      const IRStmt& s = stmts[tp->index];
      if (tp->slot < 0 || tp->slot >= static_cast<long>(s.targets.size())) continue;
      const Target* target = &s.targets[tp->slot];
      long count = counts[target];
      counts[target] = count + 1;
      if (!count) host[target] = index;
    }
  };

  auto evaluation_point = [&](const Target* target) -> long {
    for (int depth = 0; depth < 512; ++depth) {
      auto it = host.find(target);
      if (it == host.end() || it->second == len) return len;
      const IRStmt& s = stmts[it->second];
      if (s.targets.size() != 1 || !s.targets[0].is_reg() ||
          out.materialized.count(&s.targets[0]))
        return it->second;
      target = &s.targets[0];
    }
    return len;
  };

  out.active = active;
  if (std::getenv("PROM_DEBUG"))
    std::cerr << "[plan] block=" << block->id << " exit_refs=" << exit_refs.size();
  use(exit_refs, len);
  if (std::getenv("PROM_DEBUG")) {
    std::cerr << " counts=" << counts.size();
    for (const Term* tp : exit_refs)
      if (tp && tp->k == Term::K::Ref)
        std::cerr << " ref(idx=" << tp->index << ",slot=" << tp->slot << ")";
    std::cerr << "\n";
  }
  for (auto it = active.rbegin(); it != active.rend(); ++it) {
    const long index = *it;
    if (index < 0 || index >= len) continue;
    const IRStmt& stmt = stmts[index];
    const bool any_live = [&] {
      for (const Target& t : stmt.targets) {
        if (!t.is_reg()) return true;
        if (live_out.count(&t) || forced.count(&t) || counts.count(&t)) return true;
      }
      return false;
    }();
    if (!stmt.ordered && !any_live) {
      out.drop.insert(index);
      continue;
    }
    for (const Target& target : stmt.targets) {
      if (!target.is_reg()) continue;
      if (stmt.targets.size() > 1 || live_out.count(&target) || forced.count(&target) ||
          counts[&target] != 1) {
        out.materialized.insert(&target);
      } else {
        const std::set<std::string>& reads = (*live_reads)[index];
        if (!reads.empty()) {
          const long end = evaluation_point(&target);
          for (const std::string& reg : reads) {
            auto nw = next_write.find(reg);
            if (nw != next_write.end() && nw->second < end) out.conflicts.insert(&target);
          }
        }
      }
      next_write[target.reg] = index;
    }
    use((*references)[index], index);
  }
  out.counts = counts;
  return out;
}

namespace {

// ---------------------------------------------------------------------------------------------
// ah module helpers
// ---------------------------------------------------------------------------------------------

// flow.js aj: the positive number index of `x[n]` when the base peels to `pred`.
long arg_index(const Term* t, const std::function<bool(const Term*)>& pred,
               const std::function<const Term*(const Term*)>& peel) {
  const Term* n = up(t);
  if (!n || n->kind != JK::Index) return -1;
  if (!pred(peel(n->a.get()))) return -1;
  const Term* idx = up(peel(n->b.get()));
  if (!idx || idx->kind != JK::Number) return -1;
  return static_cast<long>(idx->num);
}

// flow.js al: the dispatcher's argument signature.
struct Signature {
  long arity = 0;
  bool rs = false;
};

Signature region_signature(detect::Instance& vm, const std::vector<Block*>& blocks) {
  Signature out;
  const std::function<const Term*(const Term*)> peel =
      [](const Term* t) -> const Term* { return up(t); };
  const std::function<bool(const Term*)> is_slot = [&](const Term* t) -> bool {
    const Binding* b = de(t);
    if (!b) return false;
    // flow.js al: only the argument table (f = container.args) defines the signature.
    return b == vm.container.args;
  };
  walk_region_terms(blocks, [&](Block*, IRStmt&, Term& t) {
    if (t.k != Term::K::Node) return;
    if (t.kind == JK::Index && is_slot(peel(t.a.get()))) {
      long idx = arg_index(&t, is_slot, peel);
      if (idx >= 1 && std::to_string(idx) ==
                          std::to_string(static_cast<long>(idx))) {  // integer check
        // Number.isInteger already implied by the cast round-trip below
      }
      if (idx >= 1) {
        const Term* raw = up(t.b.get());
        if (raw && raw->kind == JK::Number && raw->num == static_cast<double>(idx))
          out.arity = std::max(out.arity, idx);
      }
    }
    if (t.kind == JK::Name && de(&t) == vm.container.args) out.rs = true;
  });
  return out;
}

// flow.js at: the per-region cell-token analysis (xi in-maps, Si Je maps, us).
struct CellsAnalysis {
  std::map<const Block*, std::map<std::string, std::string>> xi;
  std::map<const Block*, std::map<std::string, std::string>> Si;
  std::function<std::string(const Block*, const Term*, const std::map<std::string, std::string>&,
                            const std::map<std::string, std::string>&)>
      us;
  std::map<const Block*, std::map<std::string, std::string>> os;  // block.os (in-maps)
};

// flow.js v(block, term): follow Ref terms to their defining expression.
const Term* resolve_term(const Block* block, const Term* term) {
  const Term* cur = term;
  for (int i = 0; i < 256 && cur && cur->k == Term::K::Ref; ++i) {
    if (cur->index < 0 || cur->index >= static_cast<long>(block->statements.size())) return cur;
    const IRStmt& s = block->statements[cur->index];
    const Term* next = nullptr;
    if (s.exprs.size() == s.targets.size())
      next = cur->slot < static_cast<long>(s.exprs.size()) ? s.exprs[cur->slot].get() : nullptr;
    else if (s.targets.size() == 1 && !s.exprs.empty())
      next = s.exprs[0].get();
    if (!next) return cur;
    cur = next;
  }
  return cur;
}

CellsAnalysis cells_analysis(detect::Instance& vm, Graph& graph, const Graph::Region& fn) {
  CellsAnalysis out;
  const std::function<bool(const Term*)> slot_pred = [&](const Term* t) -> bool {
    const Binding* b = de(t);
    if (!b) return false;
    return b == vm.container.args || b == vm.container.upvals || b == vm.container.qn;
  };
  const std::function<bool(const Term*)> alloc_pred = [&](const Term* t) -> bool {
    if (!vm.upvalues) return false;
    return de(t) == vm.upvalues->alloc;
  };
  const std::function<const Term*(const Term*)> peel = [](const Term* t) -> const Term* {
    return up(t);
  };

  // Shared state for the token lambda (it outlives this function through CellsAnalysis::us).
  struct TokenState {
    std::map<const Term*, long> ss;
    std::function<bool(const Term*)> slot_pred;
    std::function<bool(const Term*)> alloc_pred;
    detect::Instance* vm = nullptr;
  };
  auto state = std::make_shared<TokenState>();
  state->vm = &vm;
  state->slot_pred = slot_pred;
  state->alloc_pred = alloc_pred;

  // flow.js: statement index of each closure-creating call term (at's first loop).
  for (Block* block : fn.blocks) {
    for (IRStmt& stmt : block->statements) {
      for (auto& expr : stmt.exprs) {
        if (!expr || expr->k != Term::K::Node || expr->kind != JK::Call) continue;
        if (expr->a && state->alloc_pred(resolve_term(block, expr->a.get()))) state->ss[expr.get()] = stmt.index;
      }
    }
  }

  // flow.js f: the cell token of one expression in a statement's context.
  auto token_of = [state](const Block* block, const Term* term,
                          const std::map<std::string, std::string>& in_map,
                          const std::map<std::string, std::string>& je_map) -> std::string {
    LIFT_DBG("token_of enter");
    if (!term) return "";
    if (term->k == Term::K::Ref) {
      auto it = je_map.find(std::to_string(term->index) + "." + std::to_string(term->slot));
      return it == je_map.end() ? "" : it->second;
    }
    if (term->k == Term::K::Live) {
      auto it = in_map.find(term->reg);
      return it == in_map.end() ? "" : it->second;
    }
    long idx = arg_index(term, state->slot_pred, [block](const Term* t) -> const Term* {
      return up(resolve_term(block, t));
    });
    if (idx >= 0) return "param:" + std::to_string(idx);
    if (term->kind == JK::Call) {
      const Term* base = resolve_term(block, term->a.get());
      if (state->alloc_pred(base)) {
        auto it = state->ss.find(term);
        if (it != state->ss.end())
          return "alloc:" + std::to_string(block->id) + ":" + std::to_string(it->second);
      }
    }
    return "";
  };

  // flow.js o(b): live-in keys per block (base = the lowered register live-ins).
  std::map<const Block*, std::set<std::string>> live_in;
  std::map<const Block*, std::set<std::string>> live_out;
  for (Block* b : fn.blocks) {
    live_in[b] = b->ue;
    live_out[b] = {};
  }
  {
    std::vector<Block*> rev(fn.blocks.rbegin(), fn.blocks.rend());
    for (int pass = 0; pass < 1000; ++pass) {
      bool changed = false;
      for (Block* b : rev) {
        std::set<std::string> out_keys;
        for (Block* s : b->successors)
          if (fn.members.count(s->id))
            for (const std::string& r : live_in[s]) out_keys.insert(r);
        // flow.js f: the live-in set starts from the upward-exposed registers and only grows.
        std::set<std::string> in_keys = b->ue;
        for (const std::string& r : out_keys) in_keys.insert(r);
        for (const std::string& r : out_keys)
          if (!b->written.count(r)) in_keys.insert(r);
        if (out_keys != live_out[b] || in_keys != live_in[b]) {
          live_out[b] = out_keys;
          live_in[b] = in_keys;
          changed = true;
        }
      }
      if (!changed) break;
    }
  }

  auto project = [](const std::map<std::string, std::string>& m,
                    const std::set<std::string>& keys) {
    std::map<std::string, std::string> out_map;
    for (const std::string& k : keys) {
      auto it = m.find(k);
      if (it != m.end()) out_map[k] = it->second;
    }
    return out_map;
  };

  std::map<const Block*, std::map<std::string, std::string>> in_maps;   // flow g
  std::map<const Block*, std::map<std::string, std::string>> out_maps;  // flow h
  for (Block* b : fn.blocks) {
    in_maps[b] = {};
    out_maps[b] = {};
  }

  // flow.js m: transfer a block (mutates block.Je), returns the live-out projection.
  auto transfer = [&](Block* block) {
    std::map<std::string, std::string> in = in_maps[block];
    std::map<std::string, std::string> je;
    for (const IRStmt& stmt : block->statements) {
      const bool single = stmt.targets.size() == 1 && stmt.exprs.size() == 1;
      for (size_t slot = 0; slot < stmt.targets.size(); ++slot) {
        const Target& target = stmt.targets[slot];
        std::string token =
            single ? token_of(block, stmt.exprs[0].get(), in, je) : "";
        je[std::to_string(stmt.index) + "." + std::to_string(slot)] = token;
        if (target.is_reg()) in[target.reg] = token;
      }
    }
    block->Je = je;
    return project(in, live_out[block]);
  };

  // flow.js n: join the predecessors' live-out projections onto this block's live-in keys.
  auto join = [&](Block* block) {
    std::map<std::string, std::string> joined;
    if (block == fn.entry) return joined;
    for (Block* pred : block->predecessors) {
      if (!fn.members.count(pred->id)) continue;
      const auto& pred_out = out_maps[pred];
      if (pred_out.empty()) continue;
      for (const std::string& key : live_in[block]) {
        auto it = pred_out.find(key);
        if (it == pred_out.end()) continue;
        auto j = joined.find(key);
        if (j == joined.end()) joined[key] = it->second;
        else if (j->second != it->second) j->second = "";  // conflicting -> top
      }
    }
    return joined;
  };

  for (int pass = 0; pass < 1000; ++pass) {
    bool changed = false;
    for (Block* block : fn.blocks) {
      std::map<std::string, std::string> in = join(block);
      const bool diff = in != in_maps[block];
      if (pass && !diff) continue;
      if (diff) {
        in_maps[block] = in;
        changed = true;
      }
      std::map<std::string, std::string> si = transfer(block);
      if (si != out_maps[block]) {
        out_maps[block] = si;
        changed = true;
      }
    }
    if (!changed) break;
  }

  for (Block* block : fn.blocks) {
    out.os[block] = in_maps[block];
    block->os = in_maps[block];
  }
  // flow.js ae.f: the register -> token mapper over live-in projections.
  out.us = token_of;
  return out;
}


// ---------------------------------------------------------------------------------------------
// ah: the lifter
// ---------------------------------------------------------------------------------------------

S to_s(const std::string& x) { return S(x.begin(), x.end()); }
std::string to_std(const S& x) { return std::string(x.begin(), x.end()); }

std::vector<NP> one_of(NP v) {
  std::vector<NP> out;
  out.push_back(std::move(v));
  return out;
}

// flow.js ah.ah (vector form): drop trailing continues/empty if-chains, then make a block.
NP trimmer(std::vector<NP> statements) {
  trim_trailing(statements);
  return js::make_block(std::move(statements));
}

struct Emitter {
  Block* block = nullptr;
  std::vector<NP> statements;
  std::function<NP()> condition;
  std::function<NP()> returns;
};

struct Violation {
  long small = -1;
  long large = -1;
};

struct EmitResult {
  std::vector<NP> out;
  NP condition;
  NP returns;
  bool has_violation = false;
  Violation violation;
  std::vector<std::pair<long, long>> violations;
};

// flow.js ot's context object `m`.
struct FnCtx {
  const Graph::Region* fn = nullptr;
  long depth = 0;
  std::vector<S> params;
  Structure structure;
  std::set<long> Ns;
  std::set<long> labelled;
  UnionFind webs;
  std::map<std::string, S> en;
  std::map<std::string, std::string> cells;
  std::map<std::string, std::string> st;
  std::set<std::string> used;
  std::map<Block*, Emitter> emitters;
  Block* block = nullptr;
  CellsAnalysis analysis;
  std::function<std::string(const Term*)> xe;
};


class Lifter {
 public:
  Lifter(detect::Instance& vm, Graph& cfg, LiftOptions options)
      : vm_(vm), cfg_(cfg), options_(options) {
    counter_ = options.counter;
    for (const Graph::Region& fn : cfg_.functions) He_[fn.id] = &fn;
    if (vm_.wrapper)
      for (Binding* b : vm_.wrapper->bindings)
        if (b) ls_.insert(b);
    for (const auto& [role, binding] : vm_.roles) {
      if (!binding) continue;
      as_.insert(binding);
      cs_[binding] = role;
    }
    tt_ = [this](const Term* t) {
      return vm_.upvalues ? pred_term(vm_.upvalues->Zt, t) : false;
    };
    fs_ = [this](const Term* t) {
      return vm_.upvalues ? pred_term(vm_.upvalues->Mn, t) : false;
    };
    ds_ = [this](const Term* t) {
      return vm_.upvalues ? pred_term(vm_.upvalues->Jt, t) : false;
    };
  }

  LiftResult lift();

 private:
  static bool pred_term(const std::function<bool(const JN*)>& p, const Term* t) {
    if (!p || !t) return false;
    if (t->raw) return p(t->raw);
    if (t->k == Term::K::Node && t->kind == JK::Name && t->binding) {
      JN tmp(JK::Name);
      tmp.str = t->str;
      tmp.binding = t->binding;
      return p(&tmp);
    }
    return false;
  }

  std::string fresh(const std::string& prefix) { return prefix + std::to_string(++counter_); }
  void warn(const std::string& kind, const std::string& detail_json) {
    warnings_.push_back({kind, detail_json});
  }

  // flow.js T: the creator of a call base (through aliases).
  const detect::CreatorInfo* creator_of(const Term* base) const {
    if (!base) return nullptr;
    const JN* node = base->raw;
    if (!node && base->k == Term::K::Node && base->kind == JK::Name) return nullptr;
    if (!node) return nullptr;
    return vm_.resolve_creator(node);
  }

  // flow.js hs: the call's result may be discharged into the lifted code.
  bool dischargable(Block* block, const Term* call) const {
    if (!call || call->k != Term::K::Node || call->kind != JK::Call || !call->a) return false;
    const Term* base = resolve(block, call->a.get());
    const Binding* b = de(base);
    if (!b) return false;
    const bool reachable = ls_.count(b) || pred_term(vm_.upvalues ? vm_.upvalues->Jt : nullp(), base);
    if (!reachable) return false;
    if (as_.count(b)) return false;
    if (creator_of(base)) return false;
    return b != vm_.nr;
  }

  static const std::function<bool(const JN*)>& nullp() {
    static const std::function<bool(const JN*)> f = [](const JN*) { return false; };
    return f;
  }

  // flow.js v (peel): follow a Ref chain to its defining expression inside `block`.
  const Term* resolve(Block* block, const Term* term) const {
    const Term* cur = term;
    for (int i = 0; i < 256 && cur && cur->k == Term::K::Ref; ++i) {
      if (cur->index < 0 ||
          cur->index >= static_cast<long>(block->statements.size()))
        return cur;
      const IRStmt& s = block->statements[cur->index];
      const Term* next = nullptr;
      if (s.exprs.size() == s.targets.size())
        next = cur->slot < static_cast<long>(s.exprs.size()) ? s.exprs[cur->slot].get() : nullptr;
      else if (s.targets.size() == 1 && !s.exprs.empty())
        next = s.exprs[0].get();
      if (!next) return cur;
      cur = next;
    }
    return cur;
  }

  // flow.js gs: the cell token recorded for a (statement, slot).
  std::string gs(Block* block, long stmt, long slot) const {
    auto it = block->Je.find(std::to_string(stmt) + "." + std::to_string(slot));
    return it == block->Je.end() ? "" : it->second;
  }

  // flow.js Qe: the fresh name for a web root.
  S qe(FnCtx& ctx, const std::string& web) {
    auto it = ctx.en.find(web);
    if (it == ctx.en.end()) it = ctx.en.emplace(web, to_s(fresh("v"))).first;
    ctx.used.insert(to_std(it->second));
    return it->second;
  }

  // flow.js nn: the cell name for a token.
  std::string nn(FnCtx& ctx, const std::string& token) {
    if (token.empty()) return "";
    auto it = ctx.cells.find(token);
    if (it != ctx.cells.end()) {
      ctx.used.insert(it->second);
      return it->second;
    }
    if (token.rfind("alloc:", 0) != 0) return "";
    std::string cell = fresh("u");
    ctx.cells[token] = cell;
    ctx.st[cell] = token;
    ctx.used.insert(cell);
    return cell;
  }

  // flow.js it: the dispatcher's parameter table.
  NP it(const FnCtx& ctx) {
    std::vector<NP> items;
    for (const S& p : ctx.params) items.push_back(js::make_item(js::make_name(p)));
    items.push_back(js::make_item(js::make_vararg()));
    return js::make_table(std::move(items));
  }

  // flow.js ks: the expression for a wrapper role.
  NP ks(const FnCtx& ctx, const std::string& role) {
    if (role == "varargs") {
      if (options_.varargs) {
        NP copy = clone_jn(*options_.varargs);
        auto strip = [](NP& slot) {
          if (slot) {
            slot->binding = nullptr;
            slot->bindings.clear();
          }
        };
        js::transform(copy, strip);
        return copy;
      }
      std::vector<NP> items;
      items.push_back(js::make_item(js::make_vararg()));
      return js::make_table(std::move(items));
    }
    if (role == "env") return js::make_name(u"_ENV");
    return js::make_name(to_s(role));
  }

  // Generic renderer over Terms (flow.js Hr through the duck-typed tree).
  NP render_generic(const Term* term, const std::function<NP(const Term*)>& render) {
    switch (term->kind) {
      case JK::Nil: return js::make_nil();
      case JK::True: case JK::False: return js::make_boolean(term->kind == JK::True);
      case JK::Number: return js::make_number(term->num);
      case JK::String: return js::make_string(term->str);
      case JK::Vararg: return js::make_vararg();
      case JK::Name: {
        NP n = js::make_name(term->str);
        n->binding = term->binding;  // kept for the re-seat pass (flow.js clone semantics)
        return n;
      }
      case JK::Binary: {
        NP lhs = render(term->a.get());
        NP rhs = render(term->b.get());
        return js::make_binary(term->op, std::move(lhs), std::move(rhs));
      }
      case JK::Unary: return js::make_unary(term->op, render(term->a.get()));
      case JK::Paren: return js::make_paren(render(term->a.get()));
      case JK::Index: {
        NP base = render(term->a.get());
        NP key = render(term->b.get());
        return js::make_index(std::move(base), std::move(key));
      }
      case JK::Call: {
        NP base = render(term->a.get());
        std::vector<NP> args;
        for (const Term& a : term->list) args.push_back(render(&a));
        return js::make_call(std::move(base), std::move(args));
      }
      case JK::MethodCall: {
        NP base = render(term->a.get());
        std::vector<NP> args;
        for (const Term& a : term->list) args.push_back(render(&a));
        return js::make_method_call(std::move(base), term->str, std::move(args));
      }
      case JK::Table: {
        std::vector<NP> entries;
        for (size_t i = 0; i < term->list.size(); ++i) {
          // flow.js renders a keyed entry's key before its value.
          if (i < term->keyed.size() && term->keyed[i] && i < term->list2.size()) {
            NP key = render(&term->list2[i]);
            NP value = render(&term->list[i]);
            entries.push_back(js::make_entry(std::move(key), std::move(value)));
          } else {
            entries.push_back(js::make_item(render(&term->list[i])));
          }
        }
        return js::make_table(std::move(entries));
      }
      case JK::Function: {
        NP body = term->body ? clone_jn(*term->body) : js::make_block({});
        return js::make_func(term->params, std::move(body), term->w);
      }
      default:
        if (term->raw) return clone_jn(*const_cast<JN*>(term->raw));
        return js::make_nil();
    }
  }

  // flow.js bs: render one IR term to JN.
  NP bs(const Term* term, FnCtx& ctx, const std::function<NP(const Term*)>& render) {
    try {
    if (!term || term->k != Term::K::Node) return js::make_nil();
    if (term->kind == JK::Index && term->a) {
      LIFT_DBG("bs index enter");
      const Term* resolved = resolve(ctx.block, term->a.get());
      LIFT_DBG("bs resolved");
      if (tt_(resolved)) {
        LIFT_DBG("bs tt true");
        std::string xe_token = ctx.xe(term->b.get());
        LIFT_DBG("bs xe done");
        std::string token = nn(ctx, xe_token);
        if (std::getenv("PROM_DEBUG")) std::cerr << "[bs-tok] block=" << ctx.block->id << " xe=" << xe_token << " nn=" << token << "\n";
        LIFT_DBG("bs nn done");
        if (!token.empty()) return js::make_name(to_s(token));
      }
      const bool is_env = env_role() && de(resolved) == env_role();
      const bool is_args = de(resolved) == vm_.container.args;
      if (std::getenv("PROM_DEBUG")) {
        std::string bname = (term->b && term->b->k == Term::K::Node && term->b->kind == JK::Name)
                                ? to_std(term->b->str) : "?";
        std::cerr << "[bs] index base=" << bname
                  << " resolved_k=" << (resolved ? (int)resolved->k : -1)
                  << " resolved_kind=" << (resolved ? (int)resolved->kind : -1)
                  << " tt=" << tt_(resolved)
                  << " is_env=" << is_env << " is_args=" << is_args
                  << " env=" << (void*)vm_.env << " de=" << (void*)de(resolved)
                  << " env_role=" << (void*)env_role() << "\n";
      }
      if (is_env || is_args) {
        NP rendered = render(term->b.get());
        JN* idx = js::unparen(rendered.get());
        if (is_env) {
          if (idx && idx->kind == JK::String && js::plain_identifier_public(idx->str))
            return js::make_name(idx->str);
          return js::make_index(js::make_name(u"_ENV"), std::move(rendered));
        }
        if (idx && idx->kind == JK::Number && idx->num >= 1 &&
            idx->num <= static_cast<double>(ctx.params.size())) {
          long n = static_cast<long>(idx->num);
          return js::make_name(ctx.params[n - 1]);
        }
        return js::make_index(it(ctx), std::move(rendered));
      }
    }
    if (term->kind == JK::Call && term->a && creator_of(up(term->a.get()))) {
      NP c = ms(term, ctx);
      if (c) return c;
    }
    if (term->kind == JK::Name && term->binding) {
      if (term->binding == vm_.container.args) return it(ctx);
      auto role = cs_.find(term->binding);
      if (role != cs_.end()) return ks(ctx, role->second);
    }
    return render_generic(term, render);
    } catch (const std::exception& e) {
      void* frames[24];
      int n = backtrace(frames, 24);
      char** syms = backtrace_symbols(frames, n);
      std::cerr << "[tn] bs exception: " << e.what()
                << " kind=" << (term ? (int)term->kind : -1) << "\n";
      for (int i = 1; i < n && i < 8; ++i) std::cerr << "  " << syms[i] << "\n";
      free(syms);
      throw;
    }
  }

  // flow.js ms: a call to a closure creator becomes the lifted closure.
  NP ms(const Term* call, FnCtx& ctx) {
    if (!call || call->list.empty()) return nullptr;
    const Term* id_term = up(&call->list[0]);
    if (!id_term || id_term->kind != JK::Number) return nullptr;
    auto it = He_.find(static_cast<long>(id_term->num));
    if (it == He_.end()) {
      warn("missing-closure",
           "{\"kind\":\"missing-closure\",\"id\":" +
               std::to_string(static_cast<long>(id_term->num)) +
               ",\"block\":" + std::to_string(ctx.block->id) + "}");
      return nullptr;
    }
    std::vector<std::string> args =
        call->list.size() > 1 ? ws(&call->list[1], ctx) : std::vector<std::string>{};
    return ot(*it->second, args, ctx.depth + 1);
  }

  // flow.js ws: the upvalue table of a closure call -> cell tokens.
  std::vector<std::string> ws(const Term* arg, FnCtx& ctx) {
    std::vector<std::string> out;
    const Term* cur = resolve(ctx.block, arg);
    const Term* table = up(cur);
    if (!table || table->kind != JK::Table) {
      if (arg)
        warn("opaque-upvalues",
             "{\"kind\":\"opaque-upvalues\",\"block\":" + std::to_string(ctx.block->id) + "}");
      return out;
    }
    for (size_t i = 0; i < table->list.size(); ++i) {
      if (i < table->keyed.size() && table->keyed[i]) {
        out.push_back("");
        continue;
      }
      std::string token = ctx.xe(&table->list[i]);
      std::string cell = nn(ctx, token);
      if (cell.empty())
        warn("opaque-upvalue",
             "{\"kind\":\"opaque-upvalue\",\"block\":" + std::to_string(ctx.block->id) +
                 ",\"slot\":" + std::to_string(i + 1) + ",\"token\":\"" + token + "\"}");
      out.push_back(cell);
    }
    return out;
  }

  Emitter& H(Block* block, FnCtx& ctx) {
    auto it = ctx.emitters.find(block);
    if (it != ctx.emitters.end()) return it->second;
    Emitter out;
    out.block = block;
    auto placed = ctx.emitters.emplace(block, std::move(out));
    Emitter& ref = placed.first->second;
    ctx.block = block;
    ys(ref, block, ctx);
    return ref;
  }

  // flow.js xs: render one IR statement.
  std::vector<NP> xs(long stmt_index, const IRStmt& stmt, FnCtx& ctx,
                     const std::function<NP(const Term*)>& render,
                     const std::function<void(long)>& note) {
    const Target* single = stmt.targets.size() == 1 ? &stmt.targets[0] : nullptr;
    // flow.js xs: a store whose base peels to the upvalue table becomes a cell assignment.
    if (single && single->node && single->node->a &&
        tt_(resolve(ctx.block, single->node->a.get()))) {
      if (std::getenv("PROM_DEBUG")) std::cerr << "[xs] cell-target try\n";
      std::string token = nn(ctx, ctx.xe(single->node->b.get()));
      if (std::getenv("PROM_DEBUG")) {
        const Term* kt = single->node->b.get();
        const Term* rt = resolve_term(ctx.block, kt);
        {
          const Binding* kb = de(kt);
          std::cerr << "[xs-key] bind=" << (kb ? kb->id : -1) << " name=" << (kt && kt->kind == JK::Name ? to_std(kt->str) : std::string("?"))
                    << " inRegs=" << (kb && vm_.container.pos == kb) << "," << (kb && std::find(vm_.container.registers.begin(), vm_.container.registers.end(), kb) != vm_.container.registers.end())
                    << " spill=" << (kb && vm_.container.spill == kb) << " args=" << (kb && vm_.container.args == kb)
                    << " upv=" << (kb && vm_.container.upvals == kb) << " qn=" << (kb && vm_.container.qn == kb) << "\n";
        }
        if (kt && kt->k == Term::K::Live) {
          std::cerr << "[xs-live] reg=" << kt->reg << " os_size=" << ctx.block->os.size() << " keys:";
          for (auto& kv : ctx.block->os) std::cerr << " " << kv.first << "=" << kv.second;
          std::cerr << " | Je:";
          for (auto& kv : ctx.block->Je) std::cerr << " " << kv.first << "=" << kv.second;
          std::cerr << " | preds:";
          for (Block* pr : ctx.block->predecessors) {
            bool back = false;
            for (Block* sc : pr->successors) if (sc == ctx.block) back = true;
            std::cerr << " [" << pr->id << " succ=" << back << " pos=" << pr->os.size() << "]";
          }
          std::cerr << " | ue:";
          for (auto& r : ctx.block->ue) std::cerr << " " << r;
          std::cerr << "\n";
        }
        std::cerr << "[xs] cell-token=" << token << " key k=" << (kt ? (int)kt->k : -1)
                  << " kkind=" << (kt ? (int)kt->kind : -1) << " rk=" << (rt ? (int)rt->k : -1)
                  << " rkind=" << (rt ? (int)rt->kind : -1) << " rbase=" << (rt && rt->a ? (int)rt->a->k : -1)
                  << " rbk=" << (rt && rt->a ? (int)rt->a->kind : -1) << "\n";
      }
      if (!token.empty()) {
        NP value = render(stmt.exprs.empty() ? nullptr : stmt.exprs[0].get());
        if (stmt.ordered) note(stmt_index);
        return one_of(js::make_assignment(one_of(js::make_name(to_s(token))),
                                          one_of(std::move(value))));
      }
    }
    std::vector<NP> targets;
    for (size_t slot = 0; slot < stmt.targets.size(); ++slot) {
      const Target& t = stmt.targets[slot];
      if (t.is_reg()) {
        const std::string web =
            ctx.webs.find(def_key(ctx.block, stmt_index, static_cast<long>(slot)));
        targets.push_back(js::make_name(qe(ctx, web)));
      } else if (t.node) {
        targets.push_back(render(t.node.get()));
      }
    }
    std::vector<NP> exprs;
    for (const auto& e : stmt.exprs) exprs.push_back(render(e.get()));
    if (targets.size() == 1 && exprs.size() == 1 && exprs[0]) {
      JN* inner = js::unparen(exprs[0].get());
      if (inner && inner != exprs[0].get()) exprs[0] = clone_jn(*inner);
    }
    if (stmt.ordered) note(stmt_index);
    if (!targets.empty())
      return one_of(js::make_assignment(std::move(targets), std::move(exprs)));
    if (!exprs.empty()) return one_of(js::make_call_statement(std::move(exprs[0])));
    return {};
  }

  // flow.js Se: the label statement for a block at the head of a labelled region.
  std::vector<NP> Se(Block* block, FnCtx& ctx) {
    if (!block) return {};
    if (!ctx.structure.labels.count(block->id) || ctx.labelled.count(block->id)) return {};
    ctx.labelled.insert(block->id);
    NP label = std::make_unique<JN>(JK::Label);
    label->str = to_s("L" + std::to_string(block->id));
    return one_of(std::move(label));
  }

  // flow.js Ss: a while region.
  std::vector<NP> Ss(const Region_& region, FnCtx& ctx) {
    Emitter& header = H(region.header, ctx);
    if (std::getenv("PROM_DEBUG"))
      std::cerr << "[L] read cond (Ss-header) block=" << region.header->id << "\n";
    NP cond = wrap_not(header.condition(), region.negate);
    std::vector<NP> body = L(*region.body, ctx);
    std::vector<NP> out;
    if (std::getenv("PROM_DEBUG")) std::cerr << "[ss-nat] header=" << region.header->id << " stmts=" << header.statements.size() << " body=" << body.size() << "\n";
    if (header.statements.empty()) {
      out.push_back(js::make_while(std::move(cond), trimmer(std::move(body))));
    } else {
      // flow.js copies the cached header statements (`...d.statements`); the emitter is reused
      // by later visits, so clone rather than move them out of the cache.
      std::vector<NP> inner;
      for (NP& st : header.statements) if (st) inner.push_back(clone_jn(*st));
      NP guard =
          js::make_if(wrap_not(std::move(cond), true), js::make_block(one_of(js::make_break())));
      inner.push_back(std::move(guard));
      inner.insert(inner.end(), std::make_move_iterator(body.begin()),
                   std::make_move_iterator(body.end()));
      out.push_back(js::make_while(js::make_boolean(true), trimmer(std::move(inner))));
    }
    if (region.nt) {
      if (std::getenv("PROM_DEBUG"))
        std::cerr << "[L] read returns (Ss-nt) block=" << region.header->id << "\n";
      out.push_back(header.returns());
    }
    return out;
  }

  // flow.js L: a region tree to statements.
  std::vector<NP> L(const Region_& region, FnCtx& ctx) {
    std::vector<NP> out;
    if (region.kind == "block") {
      for (NP& s : Se(region.block, ctx)) out.push_back(std::move(s));
      Emitter& e = H(region.block, ctx);
      for (NP& s : e.statements) out.push_back(std::move(s));
      return out;
    }
    if (region.kind == "seq") {
      for (const auto& item : region.items) {
        std::vector<NP> part = L(*item, ctx);
        out.insert(out.end(), std::make_move_iterator(part.begin()),
                   std::make_move_iterator(part.end()));
      }
      return out;
    }
    if (region.kind == "return") {
      if (std::getenv("PROM_DEBUG"))
        std::cerr << "[L] read returns (return-region) block=" << region.block->id << "\n";
      out.push_back(H(region.block, ctx).returns());
      return out;
    }
    if (region.kind == "raw") {
      warn("unknown-exit",
           "{\"kind\":\"unknown-exit\",\"block\":" + std::to_string(region.block->id) + "}");
      out.push_back(std::make_unique<JN>(JK::Return));
      return out;
    }
    if (region.kind == "if") {
      Emitter& e = H(region.block, ctx);
      if (std::getenv("PROM_DEBUG"))
        std::cerr << "[L] read cond (if-region) block=" << region.block->id << "\n";
      NP cond = wrap_not(e.condition(), region.negate);
      NP then_block = js::make_block(L(*region.then_, ctx));
      NP else_block = region.else_ ? js::make_block(L(*region.else_, ctx)) : nullptr;
      out.push_back(js::make_if(std::move(cond), std::move(then_block), {}, std::move(else_block)));
      return out;
    }
    if (region.kind == "while") {
      for (NP& s : Se(region.header, ctx)) out.push_back(std::move(s));
      for (NP& s : Ss(region, ctx)) out.push_back(std::move(s));
      return out;
    }
    if (region.kind == "repeat") {
      for (NP& s : Se(region.latch, ctx)) out.push_back(std::move(s));
      Emitter& latch = H(region.latch, ctx);
      std::vector<NP> body = L(*region.body, ctx);
      body.insert(body.end(), std::make_move_iterator(latch.statements.begin()),
                  std::make_move_iterator(latch.statements.end()));
      if (std::getenv("PROM_DEBUG"))
        std::cerr << "[L] read cond (repeat-latch) block=" << region.latch->id << "\n";
      NP cond = wrap_not(latch.condition(), region.negate);
      out.push_back(js::make_repeat(trimmer(std::move(body)), std::move(cond)));
      return out;
    }
    if (region.kind == "loop") {
      for (NP& s : Se(region.header, ctx)) out.push_back(std::move(s));
      out.push_back(js::make_while(js::make_boolean(true), trimmer(L(*region.body, ctx))));
      return out;
    }
    if (region.kind == "break") {
      out.push_back(js::make_break());
      return out;
    }
    if (region.kind == "continue") {
      out.push_back(std::make_unique<JN>(JK::Continue));
      return out;
    }
    if (region.kind == "goto") {
      NP g = std::make_unique<JN>(JK::Goto);
      g->str = to_s("L" + std::to_string(region.target));
      out.push_back(std::move(g));
      return out;
    }
    if (region.kind == "labelled") {
      ctx.labelled.insert(region.id);
      NP label = std::make_unique<JN>(JK::Label);
      label->str = to_s("L" + std::to_string(region.id));
      out.push_back(std::move(label));
      for (NP& s : L(*region.region, ctx)) out.push_back(std::move(s));
      return out;
    }
    warn("unhandled-region", "{\"kind\":\"unhandled-region\",\"region\":\"" + region.kind + "\"}");
    return out;
  }

  EmitResult emit_once(const Planner::Plan& plan, Block* block, FnCtx& ctx,
                       const std::vector<std::vector<const Term*>>& refs, long exit_stmt);

  void ys(Emitter& out, Block* block, FnCtx& ctx);

  // flow.js ot: lift one function region.
  NP ot(const Graph::Region& fn, const std::vector<std::string>& args, long depth);
  std::vector<S> Fs(FnCtx& ctx, const Graph::Region& fn);

  detect::Instance& vm_;
  Graph& cfg_;
  LiftOptions options_;
  std::vector<std::pair<std::string, std::string>> warnings_;
  static std::vector<std::pair<std::string, std::string>> pending_warnings_;
  long counter_ = 0;
  std::map<long, const Graph::Region*> He_;
  std::set<const Binding*> ls_;
  std::set<const Binding*> as_;
  std::map<const Binding*, std::string> cs_;
  const Binding* env_role() const {
    for (const auto& [role, binding] : vm_.roles)
      if (role == "env") return binding;
    return nullptr;
  }
  std::function<bool(const Term*)> tt_, fs_, ds_;
  std::set<const Graph::Region*> active_;
  long ot_calls_ = 0;
  std::map<const Graph::Region*, std::shared_ptr<FnCtx>> analysis_cache_;
};

// flow.js ys inner `ae`: render the plan once.
EmitResult Lifter::emit_once(const Planner::Plan& plan, Block* block, FnCtx& ctx,
                             const std::vector<std::vector<const Term*>>& refs,
                             long exit_stmt) {
  LIFT_DBG("emit enter block=" + std::to_string(block->id));
  try {
  EmitResult result;
  const std::vector<IRStmt>& stmts = block->statements;
  const long len = static_cast<long>(stmts.size());
  const std::size_t warning_mark = warnings_.size();

  auto classify = [&](long index) -> int {  // 0=read 1=store 2=call
    const IRStmt& s = stmts[index];
    for (const Target& t : s.targets)
      if (t.node) return 1;
    for (const auto& e : s.exprs)
      if (e && has_call(e.get())) return 2;
    return 0;
  };

  long last_store = -1, last_call = -1, last_store_any = -1;
  bool violation_set = false;
  Violation violation;
  auto note = [&](long index) {
    const int cls = classify(index);
    long boundary = cls == 1 ? last_store : cls == 2 ? last_call : last_store_any;
    if (std::getenv("PROM_DEBUG")) std::cerr << "[note-nat] blk=" << block->id << " idx=" << index << " cls=" << (cls == 1 ? "store" : cls == 2 ? "call" : "read") << " boundary=" << boundary << "\n";
    if (index < boundary) {
      if (!violation_set) {
        violation = {index, boundary};
        violation_set = true;
      }
      result.violations.push_back({index, boundary});
    }
    if (index > last_store) last_store = index;
    if (cls != 0 && index > last_call) last_call = index;
    if (cls == 1 && index > last_store_any) last_store_any = index;
  };

  int render_depth = 0;
  std::function<NP(const Term*)> render = [&](const Term* term) -> NP {
    if (!term) return js::make_nil();
    if (++render_depth > 400) {
      std::cerr << "[render] DEPTH overflow block=" << block->id << " k=" << (int)term->k
                << " idx=" << term->index << " slot=" << term->slot << "\n";
      std::abort();
    }
    struct DepthDec {
      int& d;
      ~DepthDec() { --d;
      }
    } depth_dec{render_depth};
    if (term->k == Term::K::Node && term->kind == JK::Call) LIFT_DBG("render call");
    if (term->k == Term::K::Live) {
      const std::string key = live_key(block, term->reg);
      const std::string web = ctx.webs.find(key);
      if (std::getenv("PROM_DEBUG"))
        std::cerr << "[web] Live block=" << block->id << " reg=" << term->reg
                  << " key=" << key << " web=" << web << " name=" << to_std(qe(ctx, web)) << "\n";
      return js::make_name(qe(ctx, web));
    }
    if (term->k == Term::K::Ref) {
      // flow.js ad: a slot ref renders as its name only when the web is materialized;
      // otherwise the defining expression is inlined (or reported as a dangling value).
      const long idx = term->index;
      const long slot = term->slot;
      const IRStmt* ds = (idx >= 0 && idx < len) ? &stmts[idx] : nullptr;
      const Target* dt =
          (ds && slot >= 0 && slot < static_cast<long>(ds->targets.size()))
              ? &ds->targets[slot]
              : nullptr;
      if (std::getenv("PROM_DEBUG")) std::cerr << "[ref-nat] blk=" << block->id << " idx=" << idx << " slot=" << slot << " mat=" << (dt && plan.materialized.count(dt) ? 1 : 0) << " inactive=" << (std::find(plan.active.begin(), plan.active.end(), idx) == plan.active.end() ? 1 : 0) << " drop=" << (plan.drop.count(idx) ? 1 : 0) << "\n";
      if (dt && plan.materialized.count(dt)) {
        const std::string dkey = def_key(block, idx, slot);
        const std::string web = ctx.webs.find(dkey);
        if (std::getenv("PROM_DEBUG"))
          std::cerr << "[web] Ref block=" << block->id << " idx=" << idx
                    << " slot=" << slot << " key=" << dkey << " web=" << web << "\n";
        return js::make_name(qe(ctx, web));
      }
      const bool in_active =
          std::find(plan.active.begin(), plan.active.end(), idx) != plan.active.end();
      if (!in_active || plan.drop.count(idx)) {
        warn("dangling-value",
             "{\"kind\":\"dangling-value\",\"block\":" + std::to_string(block->id) +
                 ",\"at\":" + std::to_string(idx) + "}");
        return js::make_nil();
      }
      const Term* defining = definition(stmts, term);
      NP inlined = render(defining);
      if (ds && ds->ordered) note(idx);
      if (inlined && (inlined->kind == JK::Call || inlined->kind == JK::MethodCall ||
                      inlined->kind == JK::Vararg))
        inlined = js::make_paren(std::move(inlined));
      return inlined;
    }
    NP out = bs(term, ctx, render);
    // flow.js: only Call/MethodCall/Vararg results need the truncated-paren restore.
    if (term->truncated && out &&
        (out->kind == JK::Call || out->kind == JK::MethodCall || out->kind == JK::Vararg))
      out = js::make_paren(std::move(out));
    return out;
  };
  LIFT_DBG("emit render ready");

  // statements to emit (flow.js ae's `ae` filter)
  for (long index : plan.active) {
    if (plan.drop.count(index)) continue;
    const IRStmt& stmt = stmts[index];
    bool emit = false;
    for (const Target& t : stmt.targets)
      if (!t.is_reg()) emit = true;
    if (!emit)
      for (const Target& t : stmt.targets)
        if (plan.materialized.count(&t)) emit = true;
    if (!emit) {
      emit = true;
      for (const Target& t : stmt.targets) {
        auto it = plan.counts.find(&t);
        if (it != plan.counts.end() && it->second != 0) {
          emit = false;
          break;
        }
      }
    }
    if (std::getenv("PROM_DEBUG")) { std::cerr << "[emit-nat] block=" << block->id << " stmt=" << index << " emit=" << emit << " counts="; for (const Target& t : stmt.targets) { auto it = plan.counts.find(&t); std::cerr << (it == plan.counts.end() ? 0 : it->second) << "/" << (plan.materialized.count(&t) ? 1 : 0) << "/" << (t.is_reg() ? 1 : 0) << ","; } std::cerr << "\n"; }
    if (!emit) continue;
    {
      std::string shape = "t:";
      for (const Target& t : stmt.targets)
        shape += t.is_reg() ? ("reg:" + t.reg + ",") : (t.node ? std::to_string((int)t.node->kind) + "," : "null,");
      shape += " e:";
      for (const auto& e : stmt.exprs)
        shape += e ? std::to_string((int)e->k) + "/" + std::to_string((int)e->kind) + "," : "null,";
      LIFT_DBG("emit stmt " + std::to_string(index) + " " + shape);
    }
    std::vector<NP> produced = xs(index, stmt, ctx, render, note);
    if (std::getenv("PROM_DEBUG")) std::cerr << "[px-nat] block=" << block->id << " stmt=" << index << " produced=" << produced.size() << "\n";
    LIFT_DBG("emit stmt done " + std::to_string(index));
    for (NP& s : produced) result.out.push_back(std::move(s));
  }

  LIFT_DBG("emit after stmts");
  if (block->terminator.kind == "branch" && block->terminator.condition) {
    const Term* cnd = block->terminator.condition;
    if (std::getenv("PROM_DEBUG")) {
      std::cerr << "[cond] block=" << block->id << " k=" << (int)cnd->k
                << " kind=" << (int)cnd->kind << " reg=" << cnd->reg
                << " idx=" << cnd->index << " slot=" << cnd->slot;
      if (cnd->k == Term::K::Ref && cnd->index >= 0 &&
          cnd->index < static_cast<long>(stmts.size())) {
        const IRStmt& ds = stmts[cnd->index];
        if (cnd->slot >= 0 && cnd->slot < static_cast<long>(ds.targets.size())) {
          const Target* dt = &ds.targets[cnd->slot];
          auto cit = plan.counts.find(dt);
          std::cerr << " defcount=" << (cit == plan.counts.end() ? -1 : cit->second)
                    << " mat=" << plan.materialized.count(dt)
                    << " drop=" << plan.drop.count(cnd->index);
        }
      }
      std::cerr << "\n";
    }
    result.condition = render(cnd);
  }
  if (exit_stmt >= 0 && exit_stmt < len && !stmts[exit_stmt].exprs.empty())
    result.returns = render(stmts[exit_stmt].exprs[0].get());
  LIFT_DBG("emit end");

  result.has_violation = violation_set;
  result.violation = violation;
  for (std::size_t i = warning_mark; i < warnings_.size(); ++i)
    result.out.push_back(nullptr);  // marker removed below
  // move the fresh warnings out for the caller to push back
  // (flow.js splices them out of this.warnings and ys pushes them back)
  std::vector<std::pair<std::string, std::string>> fresh(warnings_.begin() + warning_mark,
                                                         warnings_.end());
  warnings_.resize(warning_mark);
  // stash them in the condition slot? no — return through a side channel:
  pending_warnings_ = std::move(fresh);
  // drop the marker nulls
  result.out.erase(std::remove(result.out.begin(), result.out.end(), nullptr), result.out.end());
  return result;
  } catch (const std::exception& e) {
    void* frames[32];
    int n = backtrace(frames, 32);
    char** syms = backtrace_symbols(frames, n);
    std::cerr << "[tn] emit exception: " << e.what() << "\n";
    for (int i = 0; i < n && i < 16; ++i) std::cerr << "  " << syms[i] << "\n";
    free(syms);
    throw;
  }
}

std::vector<std::pair<std::string, std::string>> Lifter::pending_warnings_;

// flow.js ys: emit one block through the planner.
void Lifter::ys(Emitter& out, Block* block, FnCtx& ctx) {
  LIFT_DBG("ys block=" + std::to_string(block->id));
  const std::vector<IRStmt>& stmts = block->statements;
  const long len = static_cast<long>(stmts.size());
  ctx.block = block;

  auto target_at = [&](long index, long slot) -> const Target* {
    if (index < 0 || index >= len) return nullptr;
    const IRStmt& s = stmts[index];
    if (slot < 0 || slot >= static_cast<long>(s.targets.size())) return nullptr;
    return &s.targets[slot];
  };

  std::map<std::string, long> last_write;
  for (const IRStmt& s : stmts)
    for (const Target& t : s.targets)
      if (t.is_reg()) last_write[t.reg] = s.index;
  auto last_write_fn = [&](const std::string& reg) {
    auto it = last_write.find(reg);
    return it == last_write.end() ? -1L : it->second;
  };

  std::vector<std::vector<const Term*>> refs(len);
  std::vector<std::set<std::string>> lives(len);
  for (long i = 0; i < len; ++i) {
    for (const auto& e : stmts[i].exprs)
      if (e) walk_term(*e, [&](Term& t) {
        if (t.k == Term::K::Ref) refs[i].push_back(&t);
        else if (t.k == Term::K::Live) lives[i].insert(t.reg);
      });
    for (const Target& t : stmts[i].targets)
      if (t.node) walk_term(*t.node, [&](Term& term) {
        if (term.k == Term::K::Ref) refs[i].push_back(&term);
        else if (term.k == Term::K::Live) lives[i].insert(term.reg);
      });
  }

  const Block::Term_& term = block->terminator;
  std::vector<const Term*> exit_refs;
  if (term.kind == "branch" && term.condition)
    walk_term(*const_cast<Term*>(term.condition), [&](Term& t) {
      if (t.k == Term::K::Ref) exit_refs.push_back(&t);
    });
  std::set<long> condition_stmts;
  for (const Term* t : exit_refs) condition_stmts.insert(t->index);

  // walk back from the exit statement through state-register definitions (flow.js y/x)
  std::set<long> skip;
  std::vector<long> work;
  const std::string xe_reg = "r" + std::to_string(vm_.container.pos->id);  // flow.js Xe (state register)
  const std::string vr = "r" + std::to_string(vm_.container.Yt->id);          // flow.js Vr (value register)
  if (term.exit_stmt >= 0) work.push_back(term.exit_stmt);
  while (!work.empty()) {
    long idx = work.back();
    work.pop_back();
    if (skip.count(idx)) continue;
    skip.insert(idx);
    for (const Term* t : refs[idx]) {
      if (condition_stmts.count(t->index)) continue;
      const Target* def = target_at(t->index, t->slot);
      if (def && def->is_reg() && def->reg == xe_reg) work.push_back(t->index);
    }
  }

  // flow.js ps: droppable statements
  for (long i = 0; i < len; ++i) {
    bool droppable = false;
    for (const Target& t : stmts[i].targets)
      if (t.node && fs_(t.node->a.get())) {
        droppable = true;
        break;
      }
    // flow.js ps: a single dischargable expression decides on its own (targets all registers);
    // the cell-token rule only applies to the other statements.
    const bool single_discharge =
        !droppable && stmts[i].exprs.size() == 1 && dischargable(block, stmts[i].exprs[0].get());
    if (single_discharge) {
      droppable = true;
      for (const Target& t : stmts[i].targets)
        if (!t.is_reg()) droppable = false;
    }
    if (!droppable && !single_discharge && !stmts[i].ordered && !stmts[i].targets.empty()) {
      droppable = true;
      for (size_t slot = 0; slot < stmts[i].targets.size(); ++slot) {
        const Target& t = stmts[i].targets[slot];
        if (!t.is_reg()) {
          droppable = false;
          break;
        }
        if (!is_cell_token(gs(block, i, static_cast<long>(slot)))) {
          droppable = false;
          break;
        }
      }
    }
    if (droppable) skip.insert(i);
  }

  // flow.js z: the exit statement for return values
  long exit_stmt = -1;
  if (term.kind == "return" || term.kind == "unknown" ||
      (term.kind == "branch" && term.h < 0)) {
    long candidate = last_write_fn(vr);
    if (candidate >= 0 && !skip.count(candidate)) {
      bool read_later = condition_stmts.count(candidate) > 0;
      for (long i = candidate + 1; !read_later && i < len; ++i)
        for (const Term* t : refs[i])
          if (t->index == candidate) read_later = true;
      if (!read_later) {
        exit_stmt = candidate;
        skip.insert(candidate);
      }
    }
  }

  std::vector<long> active;
  for (long i = 0; i < len; ++i)
    if (!skip.count(i)) active.push_back(i);
  if (std::getenv("PROM_DEBUG")) { std::cerr << "[skip-nat] block=" << block->id << " skip="; for (long x : skip) std::cerr << x << ","; std::cerr << " active=" << active.size() << " term.index=" << term.index << " exit_stmt=" << term.exit_stmt << " kind=" << term.kind << "\n"; }

  std::vector<const Term*> exit_with_condition = exit_refs;
  if (exit_stmt >= 0)
    for (const Term* t : refs[exit_stmt]) exit_with_condition.push_back(t);

  Planner planner;
  planner.block = block;
  planner.active = active;
  planner.references = &refs;
  planner.live_reads = &lives;
  planner.exit_refs = exit_with_condition;
  planner.last_write = last_write_fn;
  for (long i : active) {
    const IRStmt& s = stmts[i];
    for (const Target& t : s.targets) {
      if (!t.is_reg()) continue;
      auto lw = last_write.find(t.reg);
      if (block->ve.count(t.reg) && lw != last_write.end() && lw->second == i)
        planner.live_out.insert(&t);
    }
  }

  std::set<const Target*> forced;
  EmitResult result;
  const long attempts = static_cast<long>(active.size()) + 16;
  for (long attempt = 0; attempt < attempts; ++attempt) {
    Planner::Plan plan = planner.plan(forced);
    if (!plan.conflicts.empty()) {
      bool added = false;
      for (const Target* t : plan.conflicts)
        if (forced.insert(t).second) added = true;
      if (added) continue;
    }
    LIFT_DBG("ys plan attempt");
    result = emit_once(plan, block, ctx, refs, exit_stmt);
    LIFT_DBG("ys emit done");
    for (auto& w : pending_warnings_) warnings_.push_back(w);
    pending_warnings_.clear();
    if (!result.has_violation) break;
    bool forced_any = false;
    auto droppable = [&](long idx) {
      if (plan.drop.count(idx)) return false;
      const Target* t0 = target_at(idx, 0);
      if (t0 && plan.materialized.count(t0)) return false;
      return true;
    };
    // flow.js: every violation forces its first droppable statement (no early exit).
    for (const auto& v : result.violations) {
      if (droppable(v.first)) {
        for (const Target& t : stmts[v.first].targets) forced.insert(&t);
        forced_any = true;
      } else if (droppable(v.second)) {
        for (const Target& t : stmts[v.second].targets) forced.insert(&t);
        forced_any = true;
      }
    }
    if (!forced_any) break;
  }
  if (result.has_violation) {
    warn("evaluation-order",
         "{\"kind\":\"evaluation-order\",\"block\":" + std::to_string(block->id) +
             ",\"small\":" + std::to_string(result.violation.small) +
             ",\"large\":" + std::to_string(result.violation.large) + "}");
  }

  out.statements = std::move(result.out);
  // flow.js: a = () => ag.condition || c.nil(); the value is re-read on every access,
  // so each read hands out a fresh copy of the stored expression.
  auto cond = std::make_shared<NP>(result.condition ? std::move(result.condition)
                                                    : js::make_nil());
  out.condition = [cond]() -> NP { return clone_jn(**cond); };
  auto ret = std::make_shared<NP>(std::move(result.returns));
  // flow.js: a.returns = () => { let a = ag.returns; let b = ar(a); ... }
  out.returns = [ret]() -> NP {
    if (!*ret) return std::make_unique<JN>(JK::Return);
    NP value = clone_jn(**ret);
    std::vector<NP> items;
    if (unpack_jn(value.get(), items)) {
      NP r = std::make_unique<JN>(JK::Return);
      r->list = std::move(items);
      return r;
    }
    std::vector<NP> args;
    args.push_back(std::move(value));
    NP call = js::make_call(js::make_name(u"unpack"), std::move(args));
    NP r = std::make_unique<JN>(JK::Return);
    r->list.push_back(std::move(call));
    return r;
  };
}

// flow.js ot: lift one function region.
NP Lifter::ot(const Graph::Region& fn, const std::vector<std::string>& args, long depth) {
  LIFT_DBG("ot enter id=" + std::to_string(fn.id));
  if (depth > 200 || active_.count(&fn)) {
    warn("recursive-closure",
         "{\"kind\":\"recursive-closure\",\"id\":" + std::to_string(fn.id) + "}");
    return js::make_func({}, js::make_block({}), false);
  }
  active_.insert(&fn);
  ++ot_calls_;

  std::shared_ptr<FnCtx> ctx;
  auto cached = analysis_cache_.find(&fn);
  if (cached != analysis_cache_.end()) {
    ctx = cached->second;
  } else {
    ctx = std::make_shared<FnCtx>();
    ctx->fn = &fn;
    ctx->depth = depth;
    ctx->structure = structure_region(cfg_, fn);
    for (const auto& [header, loop] : ctx->structure.loops)
      for (Block* m : loop->members) ctx->Ns.insert(m->id);
    ctx->webs = region_ranges(fn.blocks, fn.members);
    ctx->analysis = cells_analysis(vm_, cfg_, fn);
    if (cfg_.shared.empty()) analysis_cache_[&fn] = ctx;
  }
  LIFT_DBG("ot structure done");
  for (const auto& [kind, json] : ctx->structure.warnings) warn(kind, json);

  Signature sig = region_signature(vm_, fn.blocks);
  ctx->params.clear();
  for (long i = 0; i < sig.arity; ++i) ctx->params.push_back(to_s(fresh("a")));
  if (std::getenv("PROM_DEBUG")) std::cerr << "[pos] pos=" << (vm_.container.pos ? vm_.container.pos->id : -1) << " Yt=" << (vm_.container.Yt ? vm_.container.Yt->id : -1) << " regs=" << vm_.container.registers.size() << "\n";
  ctx->xe = [ctx](const Term* t) -> std::string {
    if (!ctx->analysis.us) { LIFT_DBG("xe us EMPTY"); return ""; }
    LIFT_DBG("xe call");
    std::string r = ctx->analysis.us(ctx->block, t, ctx->block->os, ctx->block->Je);
    LIFT_DBG("xe done");
    return r;
  };
  for (size_t i = 0; i < args.size(); ++i)
    if (!args[i].empty()) ctx->cells["param:" + std::to_string(i + 1)] = args[i];
  LIFT_DBG("ot before H loop");
  for (Block* block : fn.blocks) H(block, *ctx);
  LIFT_DBG("ot H loop done");

  std::vector<S> cell_decls = Fs(*ctx, fn);
  LIFT_DBG("ot before L");
  std::vector<NP> body = L(*ctx->structure.region, *ctx);
  LIFT_DBG("ot L done");

  std::set<std::string> used_names;
  std::function<void(JN&, int)> checked_walk = [&](JN& node, int depth) {
    if (depth > 3000) {
      std::cerr << "[ot] tree depth overflow at kind=" << (int)node.kind << "\n";
      return;
    }
    if (node.kind == JK::Name) used_names.insert(to_std(node.str));
    js::for_each_child(node, [&](NP& child) {
      if (child) checked_walk(*child, depth + 1);
    });
  };
  for (std::size_t bi = 0; bi < body.size(); ++bi) {
    NP& stmt = body[bi];
    if (!stmt) continue;
    if (std::getenv("PROM_DEBUG"))
      std::cerr << "[ot] walk stmt " << bi << " of " << body.size() << "\n";
    checked_walk(*stmt, 0);
  }
  std::vector<S> kept;
  for (const auto& [web, name] : ctx->en)
    if (used_names.count(to_std(name))) kept.push_back(name);
  for (const S& cell : cell_decls)
    if (used_names.count(to_std(cell))) kept.push_back(cell);
  if (!kept.empty()) {
    NP decl = js::make_local_declaration(std::move(kept), {});
    body.insert(body.begin(), std::move(decl));
  }

  active_.erase(&fn);
  return js::make_func(ctx->params, js::make_block(std::move(body)),
                       fn.vararg || sig.rs);
}

// flow.js Fs: the cell declarations to hoist.
std::vector<S> Lifter::Fs(FnCtx& ctx, const Graph::Region& fn) {
  std::vector<S> out;
  std::map<std::string, Block*> by_id;
  for (Block* b : fn.blocks) by_id[std::to_string(b->id)] = b;
  for (const auto& [cell, token] : ctx.st) {
    if (!ctx.used.count(cell)) continue;
    const size_t first = token.find(':');
    const size_t second =
        first == std::string::npos ? std::string::npos : token.find(':', first + 1);
    Block* block = nullptr;
    if (first != std::string::npos && second != std::string::npos) {
      auto bit = by_id.find(token.substr(first + 1, second - first - 1));
      if (bit != by_id.end()) block = bit->second;
    }
    Emitter* emitter = nullptr;
    if (block) {
      auto eit = ctx.emitters.find(block);
      if (eit != ctx.emitters.end()) emitter = &eit->second;
    }
    if (block && emitter && ctx.Ns.count(block->id)) {
      NP decl = js::make_local_declaration({to_s(cell)}, {});
      emitter->statements.insert(emitter->statements.begin(), std::move(decl));
    } else {
      out.push_back(to_s(cell));
    }
  }
  return out;
}

LiftResult Lifter::lift() {
  LiftResult out;
  auto entry = He_.find(static_cast<long>(vm_.entry.O));
  if (entry == He_.end()) {
    warn("missing-entry",
         "{\"kind\":\"missing-entry\",\"id\":" +
             std::to_string(static_cast<long>(vm_.entry.O)) + "}");
    out.body = js::make_block({});
    out.warnings = warnings_;
    out.counter = counter_;
    return out;
  }
  NP fn = ot(*entry->second, {}, 0);
  out.params = fn ? fn->names : std::vector<S>{};
  out.w = fn ? fn->w : false;
  out.body = fn && fn->a ? std::move(fn->a) : js::make_block({});
  out.body = flatten_unpacks(std::move(out.body));
  out.warnings = warnings_;
  out.counter = counter_;
  return out;
}

// ---------------------------------------------------------------------------------------------
// am: the 04-lift step
// ---------------------------------------------------------------------------------------------

// flow.js am.v: an assignment/declaration pair {target, source, write}.
struct MovePair {
  Binding* target = nullptr;
  const Binding* source = nullptr;
  JN* write = nullptr;
};

MovePair move_pair(JN& node) {
  MovePair out;
  if (node.kind == JK::Assignment) {
    if (node.list.size() != 1 || node.list2.size() != 1) return out;
    JN* t = js::unparen(node.list[0].get());
    JN* s = js::unparen(node.list2[0].get());
    if (!t || t->kind != JK::Name || !s || s->kind != JK::Name) return out;
    out.target = t->binding;
    out.source = s->binding;
    out.write = node.list[0].get();
    return out;
  }
  if (node.kind == JK::LocalDeclaration) {
    if (node.list.size() != 1 || node.list2.size() != 1) return out;
    JN* s = js::unparen(node.list2[0].get());
    if (!s || s->kind != JK::Name) return out;
    if (node.bindings.empty()) return out;
    out.target = node.bindings[0];
    out.source = s->binding;
    out.write = nullptr;
    return out;
  }
  return out;
}

// flow.js am.w: the wrapper arguments that are literal values, plus the move chain.
std::map<const Binding*, JN*> carried_values(detect::Instance& vm) {
  std::map<const Binding*, JN*> carried;
  if (!vm.wrapper || !vm.fe) return carried;
  JN* wrapper = vm.wrapper;
  const Binding* varargs_binding = nullptr;
  for (const auto& [role, binding] : vm.roles)
    if (role == "varargs") varargs_binding = binding;
  const size_t last_param = wrapper->bindings.size();
  for (size_t i = 0; i < wrapper->bindings.size(); ++i) {
    Binding* b = wrapper->bindings[i];
    if (!b) continue;
    if (b == varargs_binding && i + 1 == last_param) continue;  // the vararg parameter
    if (i >= vm.fe->list.size()) continue;
    JN* arg = js::unparen(vm.fe->list[i].get());
    if (!arg) continue;
    switch (arg->kind) {
      case JK::Name: case JK::Number: case JK::String: case JK::Nil:
      case JK::True: case JK::False:
        carried[b] = arg;
        break;
      default: break;
    }
  }
  JN* body = wrapper->a.get();
  if (!body) return carried;
  for (int round = 0; round < 8; ++round) {
    bool changed = false;
    js::walk(*body, [&](JN& node) {
      MovePair pair = move_pair(node);
      if (!pair.target || !pair.source) return;
      auto src = carried.find(pair.source);
      if (src == carried.end()) return;
      const std::vector<JN*>& writes = pair.target->writes;
      bool sole_write = pair.write ? (writes.size() == 1 && writes[0] == pair.write)
                                   : writes.empty();
      if (!sole_write) return;
      if (carried.count(pair.target)) return;
      carried[pair.target] = src->second;
      changed = true;
    });
    if (!changed) break;
  }
  return carried;
}

// flow.js am.y: the maximum level of the wrapper's bindings.
long wrapper_max_level(detect::Instance& vm) {
  long level = -1;
  if (!vm.wrapper) return level;
  for (Binding* b : vm.wrapper->bindings)
    if (b && b->level > level) level = b->level;
  return level;
}

}  // namespace

// flow.js tn: lift every function of the entry instance.
LiftResult lift_instance(detect::Instance& vm, Graph& graph, LiftOptions options) {
  Lifter lifter(vm, graph, options);
  return lifter.lift();
}

void devirtualize(engine::Context& ctx) {
  long layers = 0;
  long counter = 0;
  for (int round = 0; round < 32; ++round) {
    ctx.resolve();
    detect::Result found = detect::detect(ctx.chunk());
    for (const auto& [fn, reason] : found.rejected)
      ctx.bump("devirtualize.rejected." + reason, 1);
    if (std::getenv("PROM_DEBUG")) {
      long nodes = 0;
      js::walk(ctx.chunk(), [&](JN&) { ++nodes; });
      std::cerr << "[lift] round " << round << " instances=" << found.instances.size()
                << " nodes=" << nodes << "\n";
    }
    if (found.instances.empty()) break;
    for (auto& instance : found.instances) {
      // ---- flow.js af ----
      if (std::getenv("PROM_DEBUG")) std::cerr << "[lift] partition\n";
      Graph graph = partition(*instance);
      LiftOptions options;
      options.counter = counter;
      if (instance->fe && instance->wrapper) {
        const Binding* varargs_binding = nullptr;
        for (const auto& [role, binding] : instance->roles)
          if (role == "varargs") varargs_binding = binding;
        if (varargs_binding)
          for (size_t i = 0; i < instance->wrapper->bindings.size(); ++i)
            if (instance->wrapper->bindings[i] == varargs_binding &&
                i < instance->fe->list.size())
              options.varargs = instance->fe->list[i].get();
      }
      if (std::getenv("PROM_DEBUG")) std::cerr << "[lift] tn\n";
      LiftResult lifted;
      try {
        lifted = lift_instance(*instance, graph, options);
      } catch (const std::exception& e) {
        void* frames[32];
        int n = backtrace(frames, 32);
        char** syms = backtrace_symbols(frames, n);
        std::cerr << "[lift] exception: " << e.what() << "\n";
        for (int i = 0; i < n; ++i) std::cerr << "  " << syms[i] << "\n";
        free(syms);
        throw;
      }
      if (std::getenv("PROM_DEBUG")) {
        long bn = 0;
        if (lifted.body) js::walk(*lifted.body, [&](JN&) { ++bn; });
        std::cerr << "[lift] tn done body_nodes=" << bn << "\n";
      }
      counter = lifted.counter;
      for (const auto& [kind, json] : lifted.warnings) {
        ctx.warn("lift: " + kind + " " + json);
        ctx.bump("lift." + kind, 1);
      }
      // ---- flow.js z: re-seat carried locals inside the lifted body ----
      long reseated = 0;
      if (std::getenv("PROM_DEBUG")) std::cerr << "[lift] reseat\n";
      if (lifted.body) {
        std::map<const Binding*, JN*> carried = carried_values(*instance);
        const long max_level = wrapper_max_level(*instance);
        std::map<const Binding*, std::vector<JN*>> mentions;
        js::walk(*lifted.body, [&](JN& node) {
          if (node.kind != JK::Name || !node.binding) return;
          if (node.binding->kind == Binding::Kind::Global) return;
          mentions[node.binding].push_back(&node);
        });
        for (auto& [binding, nodes] : mentions) {
          auto it = carried.find(binding);
          if (it != carried.end()) {
            for (JN* node : nodes) {
              JN* value = it->second;
              const JK kind = value->kind;
              const S str = value->str;
              const double num = value->num;
              const bool w = value->w;
              Binding* b = value->binding;
              node->kind = kind;
              node->str = str;
              node->num = num;
              node->w = w;
              node->binding = b;
              node->bindings.clear();
              node->names.clear();
              node->list.clear();
              node->list2.clear();
              node->elifs.clear();
              node->a.reset();
              node->b.reset();
              node->c.reset();
              node->d.reset();
              node->els.reset();
              ++reseated;
            }
            continue;
          }
          if (max_level >= 0 && binding->level >= max_level) {
            ctx.warn("lift: carried-local " + to_std(binding->name));
            ctx.bump("lift.carried-local", 1);
          }
        }
      }
      if (reseated) ctx.bump("devirtualize.reseated", reseated);
      // ---- flow.js ae: splice the lifted body in place of the instance's call ----
      std::string how = "closure";
      if (std::getenv("PROM_DEBUG")) std::cerr << "[lift] replace\n";
      {
        JN* call = instance->fe;
        JN* return_stmt = nullptr;
        JN* cursor = call;
        for (int i = 0; i < 16 && cursor; ++i) {
          auto it = found.parents.find(cursor);
          if (it == found.parents.end()) break;
          JN* parent = it->second;
          if (parent->kind == JK::Return && parent->list.size() == 1 &&
              parent->list[0].get() == cursor) {
            return_stmt = parent;
            break;
          }
          if (parent->kind == JK::Paren) {
            cursor = parent;
            continue;
          }
          if (parent->kind == JK::Table && parent->list.size() == 1 &&
              parent->list[0]->b.get() == cursor) {
            cursor = parent;
            continue;
          }
          if (parent->kind == JK::Call && parent->list.size() == 1 &&
              parent->list[0].get() == cursor) {
            cursor = parent;
            continue;
          }
          break;
        }
        bool spliced = false;
        if (return_stmt) {
          auto pit = found.parents.find(return_stmt);
          if (pit != found.parents.end() && pit->second && pit->second->kind == JK::Block) {
            JN* block_node = pit->second;
            for (size_t i = 0; i < block_node->list.size(); ++i) {
              if (block_node->list[i].get() == return_stmt) {
                std::vector<NP> replacement;
                if (lifted.body) {
                  if (std::getenv("PROM_DEBUG"))
                    std::cerr << "[lift] splice begin stmts=" << lifted.body->list.size() << "\n";
                  size_t sidx = 0;
                  for (auto& s : lifted.body->list) {
                    if (std::getenv("PROM_DEBUG") && s) {
                      long visits = 0;
                      std::map<const JN*, int> parents;
                      std::function<void(JN&)> probe = [&](JN& n) {
                        ++visits;
                        js::for_each_child(n, [&](NP& c) {
                          if (c) ++parents[c.get()];
                        });
                        js::for_each_child(n, [&](NP& c) {
                          if (c) probe(*c);
                        });
                      };
                      probe(*s);
                      long shared = 0;
                      for (auto& [node, cnt] : parents)
                        if (cnt > 1) ++shared;
                      std::cerr << "[lift] probe stmt " << sidx
                                << " visits=" << visits
                                << " unique_paths_done shared_children=" << shared << "\n";
                    }
                    replacement.push_back(s ? clone_jn(*s) : nullptr);
                    if (std::getenv("PROM_DEBUG"))
                      std::cerr << "[lift] splice stmt done n=" << replacement.size() << "\n";
                    ++sidx;
                  }
                }
                block_node->list.erase(block_node->list.begin() + static_cast<long>(i));
                block_node->list.insert(block_node->list.begin() + static_cast<long>(i),
                                        std::make_move_iterator(replacement.begin()),
                                        std::make_move_iterator(replacement.end()));
                spliced = true;
                break;
              }
            }
          }
        }
        if (spliced) {
          how = "inline";
        } else if (call) {
          NP body = lifted.body ? std::move(lifted.body) : js::make_block({});
          call->a = js::make_paren(js::make_func({}, std::move(body), true));
          call->list.clear();
          call->list.push_back(js::make_vararg());
        }
      }
      ctx.bump("devirtualize." + how, 1);
      ctx.bump("devirtualize.blocks", static_cast<long>(graph.blocks.size()));
      ctx.bump("devirtualize.functions", static_cast<long>(graph.functions.size()));
      ++layers;
    }
    if (std::getenv("PROM_DEBUG")) {
      std::cerr << "[lift] post-passes\n";
      static int dumped = 0;
      if (dumped < 1) {
        std::ofstream d("/tmp/native_lift_body.txt");
        const std::u16string text = ctx.source();
        d << std::string(text.begin(), text.end()) << "\n";
        ++dumped;
      }
    }
    if (std::getenv("PROM_DEBUG")) std::cerr << "[lift] pp fold\n";
    // flow.js: k.run (02-fold), o.run (05-if), n.run (03-str), p.run (idioms)
    {
      const std::size_t folded = passes::fold_constants(ctx.chunk());
      if (folded) {
        ctx.note("folded " + std::to_string(folded) + " constant expression(s)",
                 static_cast<long>(folded));
        ctx.bump("fold.count", static_cast<long>(folded));
      }
    }
    if (std::getenv("PROM_DEBUG")) std::cerr << "[lift] pp cleanup\n";
    {
      const js::CleanupCounts counts = cleanup_if(ctx.chunk());
      const long total = static_cast<long>(counts.guards + counts.constants + counts.loops +
                                           counts.watermarks);
      if (total)
        ctx.note("resolved " + std::to_string(counts.guards) + " integrity guard(s), " +
                     std::to_string(counts.constants) + " constant branch(es), dropped " +
                     std::to_string(counts.loops) + " dead loop(s) and " +
                     std::to_string(counts.watermarks) + " watermark(s)",
                 total);
      const std::pair<const char*, long> bumps[] = {
          {"guards", static_cast<long>(counts.guards)},
          {"constants", static_cast<long>(counts.constants)},
          {"loops", static_cast<long>(counts.loops)},
          {"watermarks", static_cast<long>(counts.watermarks)},
          {"unreachable", static_cast<long>(counts.unreachable)},
      };
      for (const auto& bump : bumps)
        if (bump.second) ctx.bump(std::string("guards.") + bump.first, bump.second);
    }
    if (std::getenv("PROM_DEBUG")) std::cerr << "[lift] pp str\n";
    {
      const strpass::PassReport report =
          strpass::run_pass(ctx.chunk(), [&] { ctx.resolve(); });
      for (const auto& note : report.notes) ctx.note(note.first, note.second);
      for (const auto& bump : report.bumps) ctx.bump(bump.first, bump.second);
    }
    if (std::getenv("PROM_DEBUG")) std::cerr << "[lift] pp idioms\n";
    {
      const std::size_t idioms = js::run_idioms(ctx.chunk());
      if (idioms) ctx.bump("idioms", static_cast<long>(idioms));
    }
  }
  if (layers) {
    ctx.resolve();
    const std::size_t discharged = js::discharge_calls(ctx.chunk());
    if (discharged) {
      ctx.bump("devirtualize.discharged", static_cast<long>(discharged));
      ctx.resolve();
    }
    ctx.note("devirtualized " + std::to_string(layers) + " VM layer(s)", layers);
    ctx.bump("devirtualize.layers", layers);
  }
}

}  // namespace lift
}  // namespace prometheus
