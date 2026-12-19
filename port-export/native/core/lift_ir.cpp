// Port of src/flow.js modules ac, ab, ad, ae, af and ag: the VmRef IR, the dispatch intervals,
// the CFG partition, the liveness analyses, the dominator utilities and the structurer.

#include "lift.hpp"

#include "builders.hpp"
#include "detect.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <execinfo.h>
#include <unordered_set>
#include <cstdio>
#include <cstdlib>

namespace prometheus {
namespace lift {

using js::Binding;
using js::JN;
using js::JK;
using js::NP;
using js::S;

// flow.js ac.w: the expression a (statement, slot) pair points at.
const Term* stmt_expr(const IRStmt& stmt, long slot) {
  if (stmt.exprs.size() == stmt.targets.size()) {
    if (slot < 0 || slot >= static_cast<long>(stmt.exprs.size())) return nullptr;
    return stmt.exprs[slot].get();
  }
  if (stmt.targets.size() == 1 && !stmt.exprs.empty()) return stmt.exprs[0].get();
  return nullptr;
}

// flow.js ac.x: resolve a Ref to its defining expression.
const Term* definition(const std::vector<IRStmt>& stmts, const Term* term) {
  if (!term || term->k != Term::K::Ref) return nullptr;
  if (term->index < 0 || term->index >= static_cast<long>(stmts.size())) return nullptr;
  return stmt_expr(stmts[term->index], term->slot);
}

namespace {

// ASCII-only helpers for the key strings ("r3", "s2", "E5|r1").
S to_s(const std::string& x) { return S(x.begin(), x.end()); }
std::string to_std(const S& x) { return std::string(x.begin(), x.end()); }

// flow.js e.d: the expression-kind set (builders module `d`).
bool is_expr_kind(JK kind) {
  switch (kind) {
    case JK::Nil: case JK::True: case JK::False: case JK::Number: case JK::String:
    case JK::Vararg: case JK::Function: case JK::Table: case JK::Binary: case JK::Unary:
    case JK::Index: case JK::Call: case JK::MethodCall: case JK::Name: case JK::Paren:
      return true;
    default:
      return false;
  }
}

// flow.js detect de() for terms: the binding of an unparenthesised Name.
const Binding* de_term(const Term* t) {
  const Term* n = t;
  while (n && n->kind == JK::Paren) n = n->a.get();
  if (!n || n->kind != JK::Name) return nullptr;
  return n->binding;
}

// flow.js ac.Yr: the tree contains a call.
bool has_call(const JN* node) {
  if (!node) return false;
  bool found = false;
  std::function<void(const JN*)> visit = [&](const JN* n) {
    if (!n || found) return;
    if (n->kind == JK::Call || n->kind == JK::MethodCall) {
      found = true;
      return;
    }
    switch (n->kind) {
      case JK::Paren: visit(n->a.get()); break;
      case JK::Binary: visit(n->a.get()); visit(n->b.get()); break;
      case JK::Unary: visit(n->a.get()); break;
      case JK::Index: visit(n->a.get()); visit(n->b.get()); break;
      case JK::Call: case JK::MethodCall:
        visit(n->a.get());
        for (const auto& arg : n->list) visit(arg.get());
        break;
      case JK::Table:
        for (const auto& e : n->list) {
          if (e->a) visit(e->a.get());
          visit(e->b.get());
        }
        break;
      default: break;
    }
  };
  visit(node);
  return found;
}

// flow.js ac.u: the tree contains a call or an index.
bool has_call_or_index(const JN* node) {
  if (!node) return false;
  bool found = false;
  std::function<void(const JN*)> visit = [&](const JN* n) {
    if (!n || found) return;
    if (n->kind == JK::Call || n->kind == JK::MethodCall || n->kind == JK::Index) {
      found = true;
      return;
    }
    switch (n->kind) {
      case JK::Paren: visit(n->a.get()); break;
      case JK::Binary: visit(n->a.get()); visit(n->b.get()); break;
      case JK::Unary: visit(n->a.get()); break;
      default: break;
    }
  };
  visit(node);
  return found;
}

bool has_call_or_index(const Term* t) {
  if (!t || t->k != Term::K::Node) return false;
  if (t->kind == JK::Call || t->kind == JK::MethodCall || t->kind == JK::Index) return true;
  if (t->a && has_call_or_index(t->a.get())) return true;
  if (t->b && has_call_or_index(t->b.get())) return true;
  for (const auto& child : t->list)
    if (has_call_or_index(&child)) return true;
  return false;
}

// ---------------------------------------------------------------------------------------------
// ac.Xr: lower one block into IR statements
// ---------------------------------------------------------------------------------------------

struct LowerCtx {
  detect::Instance* vm = nullptr;
  std::set<const Binding*> regs;
  S Xe, Vr;
  std::map<std::string, std::pair<long, long>> defs;  // key -> (statement, slot)
  std::set<std::string> outer;                       // keys read but not defined here
  std::set<std::string> written;                     // keys defined here
};

void init_regs(LowerCtx& c) {
  const detect::Instance& vm = *c.vm;
  for (const Binding* b : vm.container.registers) c.regs.insert(b);
  c.regs.insert(vm.container.pos);
  c.Xe = to_s("r" + std::to_string(vm.container.pos->id));
  c.Vr = to_s("r" + std::to_string(vm.container.Yt->id));
}

std::string key_of(LowerCtx& c, JN* node) {
  JN* n = js::unparen(node);
  if (!n) return {};
  if (n->kind == JK::Name) {
    if (n->binding && c.regs.count(n->binding)) return "r" + std::to_string(n->binding->id);
    return {};
  }
  if (n->kind == JK::Index && c.vm->container.spill) {
    if (detect::de(n->a.get()) != c.vm->container.spill) return {};
    JN* idx = js::unparen(n->b.get());
    if (idx && idx->kind == JK::Number) return "s" + std::to_string(idx->num);
  }
  return {};
}

// flow.js ac.r: the node is one of the container's slot bindings.
bool is_slot(LowerCtx& c, JN* node) {
  JN* n = js::unparen(node);
  if (!n || n->kind != JK::Name || !n->binding) return false;
  return n->binding == c.vm->container.args || n->binding == c.vm->container.upvals ||
         n->binding == c.vm->container.qn;
}

struct Mapper {
  LowerCtx& c;

  TermPtr reg_term(const std::string& key) {
    auto it = c.defs.find(key);
    if (it != c.defs.end())
      return std::make_unique<Term>(Term::make_ref(it->second.first, it->second.second));
    c.outer.insert(key);
    return std::make_unique<Term>(Term::make_live(key));
  }

  // flow.js ac.m
  TermPtr map(JN* node) {
    if (!node) return nullptr;
    const std::string key = key_of(c, node);
    if (!key.empty()) return reg_term(key);
    if (node->kind == JK::Paren) {
      TermPtr inner = map(node->a.get());
      JN* up = js::unparen(node);
      if (inner && up && is_expr_kind(up->kind)) inner->truncated = true;
      return inner;
    }
    return clone(node);
  }

  // flow.js ac.o: clone a node with mapped children (expression shapes only).
  TermPtr clone(JN* node) {
    auto t = std::make_unique<Term>();
    t->kind = node->kind;
    t->raw = node;
    switch (node->kind) {
      case JK::Nil: case JK::True: case JK::False: case JK::Vararg:
        return t;
      case JK::Number:
        t->num = node->num;
        return t;
      case JK::String:
        t->str = node->str;
        return t;
      case JK::Name:
        t->str = node->str;
        t->binding = node->binding;
        return t;
      case JK::Binary:
        t->op = node->str;
        t->a = map(node->a.get());
        t->b = map(node->b.get());
        return t;
      case JK::Unary:
        t->op = node->str;
        t->a = map(node->a.get());
        return t;
      case JK::Index:
        t->a = map(node->a.get());
        t->b = map(node->b.get());
        return t;
      case JK::Call:
        t->a = map(node->a.get());
        for (auto& arg : node->list) t->list.push_back(std::move(*map(arg.get())));
        return t;
      case JK::MethodCall:
        t->a = map(node->a.get());
        t->str = node->str;
        for (auto& arg : node->list) t->list.push_back(std::move(*map(arg.get())));
        return t;
      case JK::Table:
        for (auto& e : node->list) {
          if (e->a) {
            t->list2.push_back(std::move(*map(e->a.get())));
            t->keyed.push_back(e->ekey);
          } else {
            t->list2.emplace_back();
            t->keyed.push_back(false);
          }
          t->list.push_back(std::move(*map(e->b.get())));
        }
        return t;
      case JK::Function:
        t->params = node->names;
        t->w = node->w;
        t->body = node->a.get();
        return t;
      default:
        return t;  // opaque source node (children unmapped)
    }
  };
};

// flow.js ac.Xr: lower one interval's statements.
Lowered lower_block(LowerCtx& c, long id, JN* stmts) {
  Lowered out;
  out.id = id;
  out.statements = stmts;
  init_regs(c);
  Mapper m{c};

  for (auto& stmt_slot : stmts->list) {
    JN* stmt = stmt_slot.get();
    if (stmt->kind == JK::CallStatement) {
      IRStmt ir;
      ir.index = static_cast<long>(out.ir.size());
      ir.exprs.push_back(m.map(stmt->a.get()));
      ir.ordered = true;
      ir.source = stmt;
      out.ir.push_back(std::move(ir));
      continue;
    }
    if (stmt->kind != JK::Assignment) {
      out.unsupported.push_back(stmt);
      continue;
    }
    if (stmt->list.size() == 1 && is_slot(c, stmt->list[0].get())) continue;  // ac.s

    std::vector<TermPtr> exprs;
    for (auto& e : stmt->list2) exprs.push_back(m.map(e.get()));

    struct Tgt {
      std::string reg;
      TermPtr node;
    };
    std::vector<Tgt> targets;
    for (auto& t : stmt->list) {
      const std::string key = key_of(c, t.get());
      if (!key.empty()) {
        targets.push_back({key, nullptr});
        continue;
      }
      JN* n = js::unparen(t.get());
      auto node = std::make_unique<Term>();
      node->raw = n;
      node->kind = n->kind;
      if (n->kind == JK::Index) {
        node->a = m.map(n->a.get());
        node->b = m.map(n->b.get());
      } else {
        node->str = n->str;
        node->binding = n->binding;
      }
      targets.push_back({"", std::move(node)});
    }

    struct Group {
      std::vector<size_t> idx;
      long at = -1;
    };
    std::vector<Group> groups;
    if (targets.size() > 1 && targets.size() == exprs.size()) {
      for (size_t i = 0; i < targets.size(); ++i) groups.push_back({{i}, static_cast<long>(i)});
    } else {
      Group g;
      for (size_t i = 0; i < targets.size(); ++i) g.idx.push_back(i);
      groups.push_back(std::move(g));
    }

    for (auto& g : groups) {
      if (g.at >= 0 && is_slot(c, stmt->list[g.at].get()) &&
          !has_call_or_index(exprs[g.idx[0]].get())) {
        continue;  // ac.s + ac.u
      }
      IRStmt ir;
      ir.index = static_cast<long>(out.ir.size());
      for (size_t i : g.idx) {
        if (i < targets.size())
          ir.targets.push_back(Target{std::move(targets[i].reg), std::move(targets[i].node)});
      }
      for (size_t i : g.idx) {
        if (i < exprs.size()) ir.exprs.push_back(std::move(exprs[i]));
      }
      ir.ordered = false;
      for (const auto& e : ir.exprs)
        if (e && has_call_or_index(e.get())) {
          ir.ordered = true;
          break;
        }
      if (!ir.ordered)
        for (const auto& t : ir.targets)
          if (t.node) {
            ir.ordered = true;
            break;
          }
      ir.source = stmt;
      for (size_t slot = 0; slot < ir.targets.size(); ++slot) {
        const Target& t = ir.targets[slot];
        if (t.is_reg()) {
          c.defs[t.reg] = {ir.index, static_cast<long>(slot)};
          c.written.insert(t.reg);
        }
      }
      out.ir.push_back(std::move(ir));
    }
  }

  out.ue = c.outer;
  out.written = c.written;
  auto exit_it = c.defs.find(to_std(c.Xe));
  if (exit_it != c.defs.end()) out.exit = exit_it->second;
  return out;
}

// flow.js ac.y: follow a Ref chain to a non-Ref expression.
const Term* peel(const std::vector<IRStmt>& stmts, const Term* term) {
  const Term* t = term;
  for (int guard = 0; t && t->k == Term::K::Ref && guard < 256; ++guard) {
    const Term* next = definition(stmts, t);
    if (!next) return t;
    t = next;
  }
  return t;
}

// flow.js ac.z / aa: classify an exit expression.
struct ExitKind {
  std::string kind = "unknown";  // unknown/return/goto/guarded/branch
  long target = -1;
  long h = -1;
  const Term* condition = nullptr;
};

ExitKind classify_exit(const std::vector<IRStmt>& stmts, const Term* term, int depth = 0) {
  ExitKind out;
  if (depth > 64) return out;
  const Term* e = peel(stmts, term);
  if (!e) {
    out.kind = "return";
    return out;
  }
  if (e->kind == JK::Number) {
    out.kind = "goto";
    out.target = static_cast<long>(e->num);
    return out;
  }
  if (e->kind == JK::Nil || e->kind == JK::Index) {
    out.kind = "return";
    return out;
  }
  if (e->kind == JK::Binary && e->op == u"or") {
    ExitKind l = classify_exit(stmts, e->a.get(), depth + 1);
    ExitKind r = classify_exit(stmts, e->b.get(), depth + 1);
    if (l.kind != "guarded") return ExitKind{};
    if (r.kind == "goto") {
      out.kind = "branch";
      out.condition = l.condition;
      out.target = l.target;
      out.h = r.target;
      return out;
    }
    if (r.kind == "return") {
      out.kind = "branch";
      out.condition = l.condition;
      out.target = l.target;
      out.h = -1;
      return out;
    }
    return ExitKind{};
  }
  if (e->kind == JK::Binary && e->op == u"and") {
    ExitKind r = classify_exit(stmts, e->b.get(), depth + 1);
    if (r.kind != "goto") return ExitKind{};
    out.kind = "guarded";
    out.condition = e->a.get();
    out.target = r.target;
    return out;
  }
  return out;
}

// flow.js ad.aa: the block's terminator.
Block::Term_ make_terminator(const std::vector<IRStmt>& stmts,
                             const std::pair<long, long>& exit) {
  Block::Term_ t;
  if (exit.first < 0 || exit.first >= static_cast<long>(stmts.size())) return t;
  const IRStmt& stmt = stmts[exit.first];
  const Term* value = stmt_expr(stmt, exit.second);
  if (!value) return t;
  ExitKind k = classify_exit(stmts, value);
  t.kind = k.kind;
  t.target = k.target;
  t.h = k.h;
  t.condition = k.condition;
  t.exit_stmt = exit.first;
  if (k.kind == "branch" && k.condition == nullptr && k.h == -1 && k.target >= 0) {
    // guarded->branch without a false target keeps the shape from classify_exit
  }
  if (k.kind == "guarded") {
    // aa() wraps a trailing guarded as branch(h=null)
    t.kind = "branch";
    t.h = -1;
  }
  t.index = exit.first;
  return t;
}

// ---------------------------------------------------------------------------------------------
// ab: dispatch intervals (Ur) and interval assignment (Wr)
// ---------------------------------------------------------------------------------------------

// flow.js ab.h: the comparison bounds of `x <op> number` against the state binding.
std::optional<std::pair<std::optional<double>, std::optional<double>>> state_bounds(
    JN* cond, const Binding* state) {
  JN* e = js::unparen(cond);
  if (!e || e->kind != JK::Binary) return std::nullopt;
  static const std::map<std::u16string, std::u16string> kFlip = {
      {u"<", u">"}, {u">", u"<"}, {u"<=", u">="}, {u">=", u"<="}};
  auto it = kFlip.find(e->str);
  if (it == kFlip.end()) return std::nullopt;
  std::u16string op = e->str;
  JN* lhs = js::unparen(e->a.get());
  JN* rhs = js::unparen(e->b.get());
  if (detect::de(lhs) != state) {
    if (detect::de(rhs) != state) return std::nullopt;
    op = it->second;
    std::swap(lhs, rhs);
  }
  if (!rhs || rhs->kind != JK::Number) return std::nullopt;
  if (op == u"<") return std::make_pair(std::optional<double>{}, std::optional<double>{rhs->num});
  if (op == u"<=")
    return std::make_pair(std::optional<double>{}, std::optional<double>{rhs->num + 1});
  if (op == u">")
    return std::make_pair(std::optional<double>{rhs->num + 1}, std::optional<double>{});
  return std::make_pair(std::optional<double>{rhs->num}, std::optional<double>{});
}

struct Interval {
  std::optional<double> lo, hi;
  JN* statements = nullptr;
  long id = -1;
  long index = 0;
};

// flow.js ab.Ur: slice the dispatch chain into intervals of the state register.
std::vector<Interval> dispatch_intervals(detect::Instance& vm) {
  std::vector<Interval> out;
  const Binding* state = vm.container.pos;

  std::function<void(JN*, double, double)> walk = [&](JN* node, double lo, double hi) {
    JN* stmts = node;
    if (stmts->list.size() == 1 && stmts->list[0]->kind == JK::If && stmts->list[0]->els) {
      JN* first = stmts->list[0].get();
      std::vector<JN*> clauses;
      clauses.push_back(first);
      for (auto& clause : first->elifs) clauses.push_back(clause.second.get());
      std::vector<std::optional<std::pair<std::optional<double>, std::optional<double>>>> bounds;
      bool all = true;
      for (JN* clause : clauses) {
        JN* cond = clause->list.empty() ? nullptr : nullptr;
        // the clause's condition lives on the If node chain: first.condition / elifs
        bounds.emplace_back();
      }
      (void)all;
      // Rebuild properly below (the clause conditions come from the If nodes).
      std::vector<JN*> conds;
      conds.push_back(first->a.get());
      for (auto& clause : first->elifs) conds.push_back(clause.first.get());
      std::vector<std::optional<std::pair<std::optional<double>, std::optional<double>>>> bs;
      bool ok = true;
      for (JN* cond : conds) {
        auto b = state_bounds(cond, state);
        if (!b) {
          ok = false;
          break;
        }
        bs.push_back(b);
      }
      if (ok) {
        double nlo = lo, nhi = hi;
        std::vector<JN*> bodies;
        bodies.push_back(first->b.get());
        for (auto& clause : first->elifs) bodies.push_back(clause.second.get());
        for (size_t i = 0; i < bs.size(); ++i) {
          if (bs[i]->second.has_value()) {
            walk(bodies[i], nlo, std::min(nhi, *bs[i]->second));
            nlo = std::max(nlo, *bs[i]->second);
          } else {
            walk(bodies[i], std::max(nlo, *bs[i]->first), nhi);
            nhi = std::min(nhi, *bs[i]->first);
          }
        }
        walk(first->els.get(), nlo, nhi);
        return;
      }
    }
    Interval iv;
    iv.lo = lo;
    iv.hi = hi;
    iv.statements = stmts;
    iv.index = static_cast<long>(out.size());
    out.push_back(iv);
  };

  walk(vm.container.dispatch->b.get(), -std::numeric_limits<double>::infinity(),
       std::numeric_limits<double>::infinity());
  return out;
}

// flow.js ab.Wr: assign ids to the intervals covering `ids`.
struct IntervalAssign {
  std::map<long, long> He;  // id -> interval index
  std::vector<Interval> dead;
  std::vector<std::pair<long, std::string>> conflicts;
};

IntervalAssign assign_intervals(std::vector<Interval>& intervals, const std::vector<long>& ids) {
  IntervalAssign out;
  for (long id : ids) {
    auto it = std::find_if(intervals.begin(), intervals.end(), [&](const Interval& iv) {
      const double v = static_cast<double>(id);
      return (!iv.lo || v >= *iv.lo) && (!iv.hi || v < *iv.hi);
    });
    if (it == intervals.end()) {
      out.conflicts.push_back({id, "outside every interval"});
      continue;
    }
    if (it->id >= 0) {
      out.conflicts.push_back({id, "interval already taken by " + std::to_string(it->id)});
      continue;
    }
    it->id = id;
    out.He[id] = it->index;
  }
  for (auto& iv : intervals)
    if (iv.id < 0) out.dead.push_back(iv);
  return out;
}

// ---------------------------------------------------------------------------------------------
// af: dominators
// ---------------------------------------------------------------------------------------------

// flow.js af: post-order DFS from `entry`.


std::vector<Block*> post_order(Block* entry,
                               const std::function<std::vector<Block*>(Block&)>& succ_of) {
  std::set<Block*> seen;
  std::vector<Block*> order;
  struct Frame {
    Block* node;
    std::vector<Block*> succ;
    size_t index = 0;
  };
  std::vector<Frame> stack;
  seen.insert(entry);
  stack.push_back({entry, succ_of(*entry), 0});
  while (!stack.empty()) {
    Frame& f = stack.back();
    if (f.index < f.succ.size()) {
      Block* next = f.succ[f.index++];
      if (seen.count(next)) continue;
      seen.insert(next);
      stack.push_back({next, succ_of(*next), 0});
      continue;
    }
    order.push_back(f.node);
    stack.pop_back();
  }
  std::reverse(order.begin(), order.end());
  return order;
}

struct DomTree {
  std::map<const Block*, const Block*> idom;
  std::map<const Block*, long> index;
};

DomTree dominators(Block* entry, const std::function<std::vector<Block*>(Block&)>& succ_of,
                   const std::function<std::vector<Block*>(Block&)>& pred_of) {
  std::vector<Block*> order = post_order(entry, succ_of);
  std::map<const Block*, long> index;
  for (size_t i = 0; i < order.size(); ++i) index[order[i]] = static_cast<long>(i);
  DomTree out;
  out.idom[entry] = entry;
  out.index = index;
  auto intersect = [&](Block* a, Block* b) {
    while (a != b) {
      while (index[a] > index[b]) a = const_cast<Block*>(out.idom.at(a));
      while (index[b] > index[a]) b = const_cast<Block*>(out.idom.at(b));
      if (a != b && index[a] == index[b]) {
        a = const_cast<Block*>(out.idom.at(a));
        b = const_cast<Block*>(out.idom.at(b));
      }
    }
    return a;
  };
  for (int pass = 0; pass < 10000; ++pass) {
    bool changed = false;
    for (Block* b : order) {
      if (b == entry) continue;
      Block* new_idom = nullptr;
      for (Block* p : pred_of(*b)) {
        if (!index.count(p) || out.idom.find(p) == out.idom.end()) continue;
        new_idom = new_idom == nullptr ? p : intersect(p, new_idom);
      }
      if (new_idom && (out.idom.find(b) == out.idom.end() || out.idom[b] != new_idom)) {
        out.idom[b] = new_idom;
        changed = true;
      }
    }
    if (!changed) break;
  }
  return out;
}

bool dominates(const std::map<const Block*, const Block*>& idom, const Block* a, const Block* b) {
  const Block* cur = b;
  for (int i = 0; i < 100000 && cur; ++i) {
    if (cur == a) return true;
    auto it = idom.find(cur);
    if (it == idom.end() || it->second == cur) return false;
    cur = it->second;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------
// ae: liveness and live-range union-find
// ---------------------------------------------------------------------------------------------

struct Liveness {
  std::map<Block*, std::set<std::string>> ue;   // live-in
  std::map<Block*, std::set<std::string>> Qr;   // live-out
};


Liveness compute_liveness(Graph& graph) {
  Liveness out;
  std::vector<Block*> blocks;
  for (auto& [id, b] : graph.blocks) blocks.push_back(b);
  for (Block* b : blocks) {
    out.ue[b] = b->ue;
    out.Qr[b] = {};
  }
  std::vector<Block*> rev(blocks.rbegin(), blocks.rend());
  for (int pass = 0; pass < 10000; ++pass) {
    bool changed = false;
    for (Block* b : rev) {
      std::set<std::string> live_out;
      for (Block* s : b->successors) {
        if (!graph.blocks.count(s->id)) continue;  // members set = blocks map
        for (const std::string& r : out.ue[s]) live_out.insert(r);
      }
      std::set<std::string> live_in = out.ue[b];
      for (const std::string& r : live_out)
        if (!b->written.count(r)) live_in.insert(r);
      if (live_out != out.Qr[b] || live_in != out.ue[b]) {
        out.Qr[b] = live_out;
        out.ue[b] = live_in;
        changed = true;
      }
    }
    if (!changed) break;
  }
  return out;
}

}  // namespace

std::string live_key(Block* block, const std::string& reg) {
  return "E" + std::to_string(block->id) + "|" + reg;
}

std::string def_key(Block* block, long stmt, long slot) {
  return "D" + std::to_string(block->id) + "|" + std::to_string(stmt) + "." +
         std::to_string(slot);
}

std::string UnionFind::find(const std::string& x) {
  std::string b = x;
  auto get = [&](const std::string& k) -> std::string {
    auto it = parent.find(k);
    return it == parent.end() ? k : it->second;
  };
  while (parent.count(b) && get(b) != b) b = get(b);
  std::string c = x;
  while (parent.count(c) && get(c) != c) {
    std::string next = get(c);
    parent[c] = b;
    c = next;
  }
  if (!parent.count(x)) parent[x] = b;
  return b;
}

void UnionFind::unite(const std::string& a, const std::string& b) {
  std::string ra = find(a);
  std::string rb = find(b);
  if (ra != rb) parent[rb] = ra;
}


// flow.js ae.es over a region: liveness inside the region, then the union-find.
UnionFind region_ranges(const std::vector<Block*>& blocks, const std::set<long>& members) {
  // live-in/out over just this region's blocks (successors outside the region are ignored,
  // matching flow.js es() which iterates `a.blocks` and checks `a.members`).
  std::map<const Block*, std::set<std::string>> ue, out, base;
  for (Block* b : blocks) {
    ue[b] = b->ue;
    base[b] = b->ue;
    out[b] = {};
  }
  std::vector<Block*> rev(blocks.rbegin(), blocks.rend());
  auto same = [](const std::set<std::string>& a, const std::set<std::string>& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
  };
  for (int pass = 0; pass < 10000; ++pass) {
    bool changed = false;
    for (Block* b : rev) {
      std::set<std::string> live_out;
      for (Block* s : b->successors)
        if (members.count(s->id))
          for (const std::string& r : ue[s]) live_out.insert(r);
      // flow.js ae.f: live-in = the block's own reads (base ue) ∪ (live-out \ written).
      std::set<std::string> live_in = base[b];
      for (const std::string& r : live_out)
        if (!b->written.count(r)) live_in.insert(r);
      if (!same(live_out, out[b]) || !same(live_in, ue[b])) {
        out[b] = live_out;
        ue[b] = live_in;
        changed = true;
      }
    }
    if (!changed) break;
  }
  // flow.js g(d, f): last definition of `reg` in `block`.
  auto def_site = [&](Block* block, const std::string& reg) -> std::string {
    for (long i = static_cast<long>(block->statements.size()) - 1; i >= 0; --i) {
      const IRStmt& stmt = block->statements[i];
      for (long slot = static_cast<long>(stmt.targets.size()) - 1; slot >= 0; --slot) {
        if (stmt.targets[slot].reg == reg) return def_key(block, i, slot);
      }
    }
    return live_key(block, reg);
  };
  UnionFind uf;
  // flow.js es/h: for each block's live-in regs, unite the block's LIVE key with
  // each in-region predecessor's last definition of that reg.
  for (Block* b : blocks) {
    for (const std::string& reg : ue[b]) {
      const std::string site = live_key(b, reg);
      uf.find(site);
      for (Block* pred : b->predecessors) {
        if (!members.count(pred->id)) continue;
        uf.unite(site, def_site(pred, reg));
      }
    }
  }
  return uf;
}

// ---------------------------------------------------------------------------------------------
// ad: sites, graph assembly and the function partition
// ---------------------------------------------------------------------------------------------

namespace {

// flow.js ad.n: the closure sites inside the container.
std::map<long, std::vector<Graph::Site>> collect_sites(detect::Instance& vm) {
  std::map<long, std::vector<Graph::Site>> sites;
  js::walk(*vm.container.fn, [&](JN& node_ref) {
    JN* node = &node_ref;
    if (node->kind != JK::Call) return;
    const detect::CreatorInfo* creator = vm.resolve_creator(node->a.get());
    if (!creator) return;
    if (node->list.empty() || !node->list[0] || node->list[0]->kind != JK::Number) return;
    Graph::Site site;
    site.arity = creator->arity;
    site.vararg = creator->vararg;
    site.call = node->list.size() > 1 ? node->list[1].get() : nullptr;
    sites[static_cast<long>(node->list[0]->num)].push_back(site);
  });
  return sites;
}

// flow.js ad.o: the branch/goto targets of a terminator.
std::vector<long> terminator_targets(const Block::Term_& t) {
  if (t.kind == "goto") return {t.target};
  if (t.kind == "branch") return t.h < 0 ? std::vector<long>{t.target}
                                         : std::vector<long>{t.target, t.h};
  return {};
}

// flow.js ad.q: BFS reachability from `start`, stopping at other region ids.
struct Reach {
  std::set<long> seen;
  std::vector<Block*> order;
};
Reach reach(Graph& g, long start, const std::set<long>& region_ids) {
  Reach out;
  Block* entry = nullptr;
  auto it = g.blocks.find(start);
  if (it == g.blocks.end()) return out;
  entry = it->second;
  std::vector<Block*> queue{entry};
  out.seen.insert(entry->id);
  for (size_t cursor = 0; cursor < queue.size(); ++cursor) {
    Block* b = queue[cursor];
    out.order.push_back(b);
    for (Block* s : b->successors) {
      if (out.seen.count(s->id)) continue;
      if (region_ids.count(s->id) && s->id != start) continue;
      out.seen.insert(s->id);
      queue.push_back(s);
    }
  }
  return out;
}

// flow.js ad.r: post-order DFS restricted to `members`.
std::vector<Block*> post_order_within(Block* entry, const std::set<long>& members) {
  std::set<long> seen;
  std::vector<Block*> order;
  struct Frame {
    Block* node;
    size_t index = 0;
  };
  std::vector<Frame> stack;
  seen.insert(entry->id);
  stack.push_back({entry, 0});
  while (!stack.empty()) {
    Frame& f = stack.back();
    if (f.index < f.node->successors.size()) {
      Block* next = f.node->successors[f.index++];
      if (!members.count(next->id) || seen.count(next->id)) continue;
      seen.insert(next->id);
      stack.push_back({next, 0});
      continue;
    }
    order.push_back(f.node);
    stack.pop_back();
  }
  std::reverse(order.begin(), order.end());
  return order;
}

// flow.js ad.t: per-region liveness written onto the blocks (use/def/Ze/ve).
void region_liveness(Graph& g, const std::vector<Block*>& blocks, const std::set<long>& members,
                     const std::string& state_reg) {
  for (Block* b : blocks) {
    b->def.clear();
    b->use.clear();
    for (const std::string& r : b->ue)
      if (r != state_reg) b->use.insert(r);
    for (const std::string& r : b->written)
      if (r != state_reg) b->def.insert(r);
    b->Ze = b->use;
    b->ve.clear();
  }
  std::vector<Block*> rev(blocks.rbegin(), blocks.rend());
  auto same = [](const std::set<std::string>& a, const std::set<std::string>& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
  };
  for (int pass = 0; pass < 10000; ++pass) {
    bool changed = false;
    for (Block* b : rev) {
      std::set<std::string> live_out;
      for (Block* s : b->successors)
        if (members.count(s->id))
          for (const std::string& r : s->Ze) live_out.insert(r);
      // flow.js t: the live-in set starts from the block's use set and adds live-out minus def.
      std::set<std::string> live_in = b->use;
      for (const std::string& r : live_out)
        if (!b->def.count(r)) live_in.insert(r);
      if (!same(live_out, b->ve) || !same(live_in, b->Ze)) {
        b->ve = live_out;
        b->Ze = live_in;
        changed = true;
      }
    }
    if (!changed) break;
  }
}

}  // namespace

Graph partition(detect::Instance& vm) {
  Graph g;
  g.vm = &vm;

  // Intervals, lowered IR and terminators (flow.js ad.p `b`/`c`).
  std::vector<Interval> intervals = dispatch_intervals(vm);
  std::vector<Lowered> lowered;
  for (Interval& iv : intervals) {
    LowerCtx ctx;
    ctx.vm = &vm;
    lowered.push_back(lower_block(ctx, -1, iv.statements));
  }

  // Sites (flow.js ad.n).
  g.sites = collect_sites(vm);

  // Interval assignment: entry id, site ids and every terminator target.
  std::set<long> ids;
  ids.insert(static_cast<long>(vm.entry.O));
  for (auto& [id, list] : g.sites) ids.insert(id);
  for (Lowered& lo : lowered) {
    Block::Term_ t = make_terminator(lo.ir, lo.exit);
    for (long target : terminator_targets(t)) ids.insert(target);
  }
  std::vector<long> sorted(ids.begin(), ids.end());
  std::sort(sorted.begin(), sorted.end());
  IntervalAssign assign = assign_intervals(intervals, sorted);
  for (size_t i = 0; i < intervals.size(); ++i) lowered[i].id = intervals[i].id;

  // Build the block map (flow.js ad.p `g`).
  std::vector<Block*> ordered;
  for (Lowered& lo : lowered) {
    if (lo.id < 0) continue;
    auto* b = new Block();
    b->id = lo.id;
    b->leaf = lo.statements;
    b->statements = std::move(lo.ir);
    b->ue = std::move(lo.ue);
    b->written = std::move(lo.written);
    b->terminator = make_terminator(b->statements, lo.exit);
    g.blocks[b->id] = b;
    ordered.push_back(b);
    if (!lo.unsupported.empty()) g.unsupported.push_back(b);
    if (b->terminator.kind == "unknown") g.unknown.push_back(b);
    for (JN* stmt : lo.unsupported) {
      IRStmt dead;
      dead.source = stmt;
      g.dead_stmts.push_back(std::move(dead));
    }
  }

  if (std::getenv("PROM_DEBUG")) {
    FILE* f = fopen("/tmp/native_terms.log", "a");
    if (f) {
      fputs("{", f);
      bool first = true;
      for (Block* b : ordered) {
        if (!first) fputs(",", f);
        first = false;
        fprintf(f, "\"%ld\":{\"kind\":\"%s\",\"B\":", b->id, b->terminator.kind.c_str());
        if (b->terminator.kind == "goto" || b->terminator.kind == "branch")
          fprintf(f, "%ld", b->terminator.target);
        else fputs("null", f);
        fputs(",\"h\":", f);
        if (b->terminator.kind == "branch" && b->terminator.h >= 0)
          fprintf(f, "%ld", b->terminator.h);
        else fputs("null", f);
        fprintf(f, ",\"cond\":%s}", b->terminator.condition ? "true" : "false");
      }
      fputs("}\n", f);
      fclose(f);
    }
  }
  // Edges and missing targets (flow.js ad.p `l`).
  for (Block* b : ordered) {
    for (long target : terminator_targets(b->terminator)) {
      auto it = g.blocks.find(target);
      if (it == g.blocks.end()) {
        g.missing.push_back({b->id, target});
        continue;
      }
      b->successors.push_back(it->second);
      it->second->predecessors.push_back(b);
    }
  }

  for (const Interval& iv : assign.dead) g.dead.insert(iv.index);
  g.conflicts = std::move(assign.conflicts);

  // ---- flow.js ad.u: the function regions ----
  std::set<long> region_ids;
  region_ids.insert(static_cast<long>(vm.entry.O));
  for (auto& [id, list] : g.sites) region_ids.insert(id);

  struct Rgn {
    long id = 0;
    std::string kind = "main";
    long arity = 0;
    bool vararg = false;
    JN* call = nullptr;
    std::vector<const Graph::Site*> site_list;
  };
  std::vector<Rgn> regions;
  {
    Rgn main;
    main.id = static_cast<long>(vm.entry.O);
    main.kind = "main";
    main.arity = vm.entry.arity;
    main.vararg = vm.entry.vararg;
    regions.push_back(main);
    for (auto& [id, list] : g.sites) {
      if (id == main.id) continue;
      Rgn r;
      r.id = id;
      r.kind = "closure";
      r.arity = list[0].arity;
      r.vararg = list[0].vararg;
      r.call = list[0].call;
      for (const Graph::Site& s : list) r.site_list.push_back(&s);
      regions.push_back(r);
    }
  }

  std::map<long, long> owner;
  std::vector<Block*> all_blocks = ordered;
  for (Rgn& r : regions) {
    auto it = g.blocks.find(r.id);
    if (it == g.blocks.end()) {
      g.missing.push_back({-1, r.id});
      continue;
    }
    Reach reach_out = reach(g, r.id, region_ids);
    std::vector<Block*> blocks = post_order_within(it->second, reach_out.seen);
    // ownership + sharing
    std::set<long> members = reach_out.seen;
    for (Block* b : blocks) {
      auto own = owner.find(b->id);
      if (own != owner.end() && own->second != r.id) {
        g.shared.push_back({b->id, own->second});  // {block, other fn}
        continue;
      }
      owner[b->id] = r.id;
    }
    region_liveness(g, blocks, members,
                    "r" + std::to_string(vm.container.pos->id));
    Graph::Region region;
    region.id = r.id;
    region.kind = r.kind;
    region.arity = r.arity;
    region.vararg = r.vararg;
    region.call = r.call;
    for (const Graph::Site* s : r.site_list) region.site_list.push_back(s);
    region.entry = it->second;
    region.members = members;
    region.blocks = blocks;
    // region live-out: the state register's live-out on the entry (flow.js stores ve on blocks)
    region.live_out = it->second->ve;
    g.functions.push_back(std::move(region));
  }

  std::set<long> owned;
  for (auto& [id, fn] : owner) owned.insert(id);
  for (Block* b : all_blocks)
    if (!owned.count(b->id)) g.orphans.push_back(b->id);

  return g;
}

// ---------------------------------------------------------------------------------------------
// ag: the structurer
// ---------------------------------------------------------------------------------------------

namespace {

// flow.js ag.f: a block ends the region (return/unknown/branch-without-false/no-successors).
bool region_end(Block* b, const std::set<long>& members) {
  const std::string& k = b->terminator.kind;
  if (k == "return" || k == "unknown") return true;
  if (k == "branch" && b->terminator.h < 0) return true;
  long in_members = 0;
  for (Block* s : b->successors)
    if (members.count(s->id)) ++in_members;
  return in_members == 0;
}

}  // namespace

Structure structure_region(Graph& graph, const Graph::Region& fn) {
  if (std::getenv("PROM_DEBUG")) {
    FILE* f = fopen("/tmp/native_members.log", "a");
    if (f) {
      std::vector<long> mem(fn.members.begin(), fn.members.end());
      std::vector<long> blk;
      for (Block* b : fn.blocks) blk.push_back(b->id);
      std::sort(mem.begin(), mem.end());
      std::sort(blk.begin(), blk.end());
      fprintf(f, "{\"entry\":%ld,\"members\":[", fn.entry ? fn.entry->id : -1);
      for (size_t i = 0; i < mem.size(); ++i) fprintf(f, "%s%ld", i ? "," : "", mem[i]);
      fputs("],\"blocks\":[", f);
      for (size_t i = 0; i < blk.size(); ++i) fprintf(f, "%s%ld", i ? "," : "", blk[i]);
      fputs("]}\n", f);
      fclose(f);
    }
  }
  Structure out;
  out.graph = &graph;
  const std::set<long>& region_members = fn.members;
  const std::vector<Block*>& region_blocks = fn.blocks;

  static Block kExit;
  kExit.id = -2;

  // flow.js ag.g: successor/predecessor maps including the EXIT pseudo-node.
  std::map<const Block*, std::vector<const Block*>> succ, pred;
  succ[&kExit] = {};
  pred[&kExit] = {};
  std::set<long> members = region_members;
  for (Block* b : region_blocks) {
    members.insert(b->id);
    succ[b] = {};
    pred[b] = {};
  }
  for (Block* b : region_blocks) {
    for (Block* s : b->successors)
      if (members.count(s->id)) {
        succ[b].push_back(s);
        pred[s].push_back(b);
      }
    if (region_end(b, members)) {
      succ[b].push_back(&kExit);
      pred[&kExit].push_back(b);
    }
  }

  auto succ_of = [&](Block& b) -> std::vector<Block*> {
    std::vector<Block*> r;
    for (const Block* c : succ[&b]) r.push_back(const_cast<Block*>(c));
    return r;
  };
  auto pred_of = [&](Block& b) -> std::vector<Block*> {
    std::vector<Block*> r;
    for (const Block* c : pred[&b]) r.push_back(const_cast<Block*>(c));
    return r;
  };

  Block* entry = fn.entry;
  DomTree dom = dominators(entry, succ_of, pred_of);
  DomTree rev = dominators(&kExit, pred_of, succ_of);  // reverse graph rooted at EXIT
  if (std::getenv("PROM_DEBUG")) {
    FILE* f = fopen("/tmp/native_idom.log", "a");
    if (f) {
      fputs("{", f);
      bool first = true;
      for (auto& [blk, par] : dom.idom) {
        if (!first) fputs(",", f);
        first = false;
        fprintf(f, "\"%ld\":%ld", blk->id, par->id);
      }
      fputs("}\n", f);
      fclose(f);
    }
  }
  out.dom_idom = dom.idom;
  out.vi_idom = rev.idom;
  out.dom_index = dom.index;

  // flow.js ag.h: natural loops.
  struct LoopInfo {
    Block* header = nullptr;
    std::vector<Block*> latches;
    std::set<Block*> members;
    Block* follow = nullptr;
    std::vector<std::pair<Block*, Block*>> exits;
    std::vector<Block*> candidates;
  };
  std::map<const Block*, LoopInfo> loops;
  // flow.js ag.h: for each edge g->s, if s dominates g then s is a header and g a latch.
  for (Block* b : region_blocks) {
    for (const Block* s : succ[b]) {
      if (s == &kExit) continue;
      if (!dominates(dom.idom, s, b)) continue;
      LoopInfo& loop = loops[s];
      if (loop.latches.empty()) loop.header = const_cast<Block*>(s);
      loop.latches.push_back(b);
    }
  }
  for (auto& [header, loop] : loops) {
    std::vector<Block*> work = loop.latches;
    for (Block* l : loop.latches) loop.members.insert(l);
    while (!work.empty()) {
      Block* b = work.back();
      work.pop_back();
      if (b == loop.header) continue;
      for (Block* p : b->predecessors) {
        if (!members.count(p->id)) continue;
        if (loop.members.count(p)) continue;
        loop.members.insert(p);
        work.push_back(p);
      }
    }
    std::set<Block*> exit_set;
    for (Block* m : loop.members) {
      for (const Block* sc : succ[m]) {
        Block* s = const_cast<Block*>(sc);
        if (s != &kExit && members.count(s->id) && loop.members.count(s)) continue;
        exit_set.insert(s);
        loop.exits.push_back({m, s});
      }
    }
    if (exit_set.size() == 1) loop.follow = *exit_set.begin();
    else
      for (Block* s : exit_set) loop.candidates.push_back(s);
  }

  // flow.js ag.i follow resolution (sorted by dom index, then reverse-idom, then pred).
  std::vector<std::pair<std::string, std::string>> warnings;
  for (auto& [header, loop] : loops) {
    if (loop.follow || loop.candidates.empty()) continue;
    std::vector<Block*> cands = loop.candidates;
    std::sort(cands.begin(), cands.end(), [&](Block* a, Block* b) {
      long ia = dom.index.count(a) ? dom.index.at(a) : 0;
      long ib = dom.index.count(b) ? dom.index.at(b) : 0;
      return ia < ib;
    });
    Block* chosen = nullptr;
    for (Block* c : cands)
      if (dominates(rev.idom, c, header)) {
        chosen = c;
        break;
      }
    if (!chosen)
      for (Block* c : cands) {
        const auto& ps = pred[header];
        if (std::find(ps.begin(), ps.end(), c) != ps.end()) {
          chosen = c;
          break;
        }
      }
    if (chosen) {
      loop.follow = chosen;
    } else {
      loop.follow = cands[0];
      std::string exits_json;
      for (size_t i = 0; i < cands.size(); ++i) {
        if (i) exits_json += ",";
        exits_json += std::to_string(cands[i]->id);
      }
      warnings.push_back({"multiple-loop-exits",
                          "{\"kind\":\"multiple-loop-exits\",\"header\":" +
                              std::to_string(header->id) + ",\"exits\":[" + exits_json + "]"});
    }
  }

  if (std::getenv("PROM_DEBUG")) {
    std::string rows = "[";
    bool first = true;
    for (auto& [header, loop] : loops) {
      if (!first) rows += ",";
      first = false;
      rows += "{\"header\":" + std::to_string(header->id) + ",\"latches\":[";
      for (size_t i = 0; i < loop.latches.size(); ++i) {
        if (i) rows += ",";
        rows += std::to_string(loop.latches[i]->id);
      }
      rows += "],\"follow\":" + (loop.follow ? std::to_string(loop.follow->id) : std::string("null")) + ",\"candidates\":[";
      for (size_t i = 0; i < loop.candidates.size(); ++i) {
        if (i) rows += ",";
        rows += std::to_string(loop.candidates[i]->id);
      }
      rows += "],\"exits\":[";
      for (size_t i = 0; i < loop.exits.size(); ++i) {
        if (i) rows += ",";
        rows += "[" + std::to_string(loop.exits[i].first->id) + "," +
                std::to_string(loop.exits[i].second->id) + "]";
      }
      rows += "]}";
    }
    rows += "]";
    std::string err = std::getenv("PROM_DEBUG") ? std::string(std::getenv("PROM_DEBUG")) : "";
    if (!err.empty()) {
      FILE* f = fopen("/tmp/native_loops.log", "a");
      if (f) { fprintf(f, "%s\n", rows.c_str()); fclose(f); }
    }
  }
  // Export the loop table (header -> Loop) before building regions.
  for (auto& [header, info] : loops) {
    auto loop = std::make_shared<Structure::Loop>();
    loop->header = info.header;
    loop->follow = info.follow;
    loop->latches = info.latches;
    loop->members = info.members;
    loop->exits = info.exits;
    out.loops[info.header] = loop;
  }

  auto loop_of = [&](Block* b) -> std::shared_ptr<Structure::Loop> {
    auto it = out.loops.find(b);
    return it == out.loops.end() ? nullptr : it->second;
  };
  auto block_in = [&](Block* b) -> Block* {
    if (!b) return nullptr;
    auto it = graph.blocks.find(b->id);
    if (it == graph.blocks.end() || !members.count(b->id)) return nullptr;
    return it->second;
  };

  std::set<const Block*> emitted;
  std::set<long> labels;

  // flow.js ag.s: break/continue for a block at the top of the active loop stack.
  auto jump = [&](Block* b, const std::vector<std::shared_ptr<Structure::Loop>>& active)
      -> std::unique_ptr<Region_> {
    const long depth = static_cast<long>(active.size());
    for (long d = depth - 1; d >= 0; --d) {
      const auto& loop = active[d];
      if (b == loop->header) {
        if (d != depth - 1) return nullptr;
        auto r = std::make_unique<Region_>();
        r->kind = "continue";
        r->block = b;
        return r;
      }
      if (b == loop->follow) {
        if (d != depth - 1) return nullptr;
        auto r = std::make_unique<Region_>();
        r->kind = "break";
        r->block = b;
        return r;
      }
    }
    return nullptr;
  };

  // flow.js ag.w: an if region from a branch terminator.
  std::function<std::unique_ptr<Region_>(Block*, Block*, std::vector<std::shared_ptr<Structure::Loop>>)>
      build_if;
  // flow.js ag.u: a seq region from `start` until `stop`.
  std::function<std::unique_ptr<Region_>(Block*, Block*, std::vector<std::shared_ptr<Structure::Loop>>, bool)>
      build_seq;
  // flow.js ag.x: emit a loop region.
  std::function<std::unique_ptr<Region_>(std::shared_ptr<Structure::Loop>,
                                         std::vector<std::shared_ptr<Structure::Loop>>)>
      build_loop;

  auto empty_seq = []() {
    auto s = std::make_unique<Region_>();
    s->kind = "seq";
    return s;
  };
  auto is_empty = [](const std::unique_ptr<Region_>& r) {
    return !r || r->kind != "seq" || r->items.empty();
  };

  auto goto_of = [&](Block* b, const std::vector<std::shared_ptr<Structure::Loop>>& active)
      -> std::unique_ptr<Region_> {
    auto jr = jump(b, active);
    if (jr) return jr;
    labels.insert(b->id);
    auto r = std::make_unique<Region_>();
    r->kind = "goto";
    r->target = b->id;
    r->block = b;
    return r;
  };

  build_seq = [&](Block* start, Block* stop, std::vector<std::shared_ptr<Structure::Loop>> active,
                  bool skip_first) -> std::unique_ptr<Region_> {
    auto region = std::make_unique<Region_>();
    region->kind = "seq";
    Block* cur = start;
    for (long guard = 0; cur && guard < 100000 && cur != stop; ++guard) {
      if (!(skip_first && guard == 0)) {
        auto jr = jump(cur, active);
        if (jr) {
          region->items.push_back(std::move(jr));
          break;
        }
      }
      if (emitted.count(cur)) {
        region->items.push_back(goto_of(cur, active));
        break;
      }
      auto loop = loop_of(cur);
      if (loop && std::find(active.begin(), active.end(), loop) == active.end()) {
        region->items.push_back(build_loop(loop, active));
        cur = loop->follow;
        continue;
      }
      emitted.insert(cur);
      {
        auto blk = std::make_unique<Region_>();
        blk->kind = "block";
        blk->block = cur;
        region->items.push_back(std::move(blk));
      }
      const Block::Term_& term = cur->terminator;
      if (term.kind == "return" || term.kind == "unknown") {
        auto r = std::make_unique<Region_>();
        r->kind = term.kind == "return" ? "return" : "raw";
        r->block = cur;
        region->items.push_back(std::move(r));
        break;
      }
      if (term.kind == "goto") {
        Block* next = nullptr;
        auto nit = graph.blocks.find(term.target);
        if (nit != graph.blocks.end()) next = block_in(nit->second);
        if (!next) {
          warnings.push_back({"missing-target",
                        "{\"kind\":\"missing-target\",\"from\":" + std::to_string(cur->id) +
                            ",\"to\":" + std::to_string(term.target) + "}"});
          break;
        }
        if (next == stop) break;
        auto loop2 = loop_of(next);
        auto jr = goto_of(next, active);
        if (jr->kind == "goto" && !emitted.count(next) &&
            (!loop2 || std::find(active.begin(), active.end(), loop2) == active.end())) {
          labels.erase(next->id);
          cur = next;
          continue;
        }
        region->items.push_back(std::move(jr));
        break;
      }
      if (term.kind == "branch") {
        Block* follow = nullptr;
        auto it = rev.idom.find(cur);
        if (it != rev.idom.end() && it->second != &kExit && it->second != cur)
          follow = const_cast<Block*>(it->second);
        if (!active.empty() && follow) {
          const auto& inner = active.back();
          if (follow != stop &&
              !(follow == inner->follow ||
                (follow == nullptr && inner->follow == nullptr))) {
            // flow.js r(h, d): the candidate is outside the innermost loop's body region
            const bool inside = inner->members.count(follow);
            const bool dominates_header =
                dominates(dom.idom, inner->header, follow);
            const bool past_follow =
                inner->follow && dominates(dom.idom, inner->follow, follow);
            if (!(inside || (dominates_header && !past_follow))) follow = nullptr;
          }
        }
        region->items.push_back(build_if(cur, follow, active));
        if (!follow || follow == stop || emitted.count(follow)) break;
        cur = follow;
        continue;
      }
      break;
    }
    return region;
  };

  build_if = [&](Block* b, Block* follow, std::vector<std::shared_ptr<Structure::Loop>> active)
      -> std::unique_ptr<Region_> {
    const Block::Term_& term = b->terminator;
    auto target_block = [&](long id) -> Block* {
      auto it = graph.blocks.find(id);
      return it == graph.blocks.end() ? nullptr : block_in(it->second);
    };
    Block* then_b = target_block(term.target);
    Block* else_b = term.h < 0 ? nullptr : target_block(term.h);
    auto then_region =
        then_b ? build_seq(then_b, follow, active, false) : empty_seq();
    std::unique_ptr<Region_> else_region;
    if (else_b) {
      else_region = build_seq(else_b, follow, active, false);
    } else {
      else_region = empty_seq();
      auto ret = std::make_unique<Region_>();
      ret->kind = "return";
      ret->block = b;
      else_region->items.push_back(std::move(ret));
    }
    auto r = std::make_unique<Region_>();
    r->kind = "if";
    r->block = b;
    r->condition = term.condition;
    if (is_empty(then_region) && !is_empty(else_region)) {
      r->negate = true;
      r->then_ = std::move(else_region);
      r->else_ = nullptr;
    } else {
      r->negate = false;
      r->then_ = std::move(then_region);
      r->else_ = is_empty(else_region) ? nullptr : std::move(else_region);
    }
    return r;
  };

  build_loop = [&](std::shared_ptr<Structure::Loop> loop,
                   std::vector<std::shared_ptr<Structure::Loop>> active)
      -> std::unique_ptr<Region_> {
    auto inner = active;
    inner.push_back(loop);
    Block* header = loop->header;
    const Block::Term_& term = header->terminator;
    auto target_block = [&](long id) -> Block* {
      auto it = graph.blocks.find(id);
      return it == graph.blocks.end() ? nullptr : block_in(it->second);
    };
    auto inside = [&](Block* b) -> bool { return b && loop->members.count(b); };
    auto follow_matches = [&](Block* t) {
      return t == loop->follow || (t == nullptr && loop->follow == nullptr);
    };
    if (term.kind == "branch") {
      Block* then_b = target_block(term.target);
      Block* else_b = term.h < 0 ? nullptr : target_block(term.h);
      bool t_in = inside(then_b), e_in = inside(else_b);
      if (t_in && !e_in && follow_matches(else_b)) {
        emitted.insert(header);
        auto r = std::make_unique<Region_>();
        r->kind = "while";
        r->header = header;
        r->block = header;
        r->condition = term.condition;
        r->negate = false;
        r->body = build_seq(then_b, header, inner, true);
        r->nt = else_b == nullptr;
        return r;
      }
      if (e_in && !t_in && follow_matches(then_b)) {
        emitted.insert(header);
        auto r = std::make_unique<Region_>();
        r->kind = "while";
        r->header = header;
        r->block = header;
        r->condition = term.condition;
        r->negate = true;
        r->body = build_seq(else_b, header, inner, true);
        r->nt = false;
        return r;
      }
    }
    if (loop->latches.size() == 1 && loop->latches[0] != header) {
      Block* latch = loop->latches[0];
      const Block::Term_& lt = latch->terminator;
      if (lt.kind == "branch") {
        Block* then_b = target_block(lt.target);
        Block* else_b = lt.h < 0 ? nullptr : target_block(lt.h);
        bool h_is_then = else_b == header && then_b == loop->follow;
        bool h_is_else = then_b == header && else_b == loop->follow;
        if (h_is_then || h_is_else) {
          emitted.insert(latch);
          auto r = std::make_unique<Region_>();
          r->kind = "repeat";
          r->latch = latch;
          r->block = latch;
          r->condition = lt.condition;
          r->negate = h_is_else;
          r->body = build_seq(header, latch, inner, true);
          return r;
        }
      }
    }
    warnings.push_back({"unstructured-loop",
                        "{\"kind\":\"unstructured-loop\",\"header\":" +
                            std::to_string(header->id) + "}"});
    auto r = std::make_unique<Region_>();
    r->kind = "loop";
    r->header = header;
    r->block = header;
    r->body = build_seq(header, nullptr, inner, true);
    return r;
  };

  auto root = build_seq(entry, nullptr, {}, false);

  // flow.js ag label pass: place labelled regions for unreached goto targets.
  for (int pass = 0; pass < 10000 && !labels.empty(); ++pass) {
    Block* pick = nullptr;
    long best = std::numeric_limits<long>::max();
    for (long label : labels) {
      auto it = graph.blocks.find(label);
      if (it == graph.blocks.end() || !members.count(it->second->id) ||
          emitted.count(it->second))
        continue;
      long idx = dom.index.count(it->second) ? dom.index.at(it->second)
                                             : std::numeric_limits<long>::max();
      if (idx < best) {
        best = idx;
        pick = it->second;
      }
    }
    if (!pick) break;
    labels.erase(pick->id);
    auto labelled = std::make_unique<Region_>();
    labelled->kind = "labelled";
    labelled->id = pick->id;
    labelled->block = pick;
    labelled->region = build_seq(pick, nullptr, {}, false);
    root->items.push_back(std::move(labelled));
  }

  // flow.js ag unplaced blocks.
  for (Block* b : region_blocks)
    if (!emitted.count(b))
      warnings.push_back({"unplaced-block",
                          "{\"kind\":\"unplaced-block\",\"block\":" +
                              std::to_string(b->id) + "}"});

  out.region = std::move(root);
  out.labels = labels;
  out.warnings = warnings;
  for (Block* b : region_blocks)
    if (!emitted.count(b)) out.unplaced.push_back(b->id);
  return out;
}

// ---------------------------------------------------------------------------------------------
// Term/JN helpers
// ---------------------------------------------------------------------------------------------

static NP clone_jn_impl(JN& node);
static long g_clone_count = 0;
NP clone_jn(JN& node) {
  {
    static thread_local std::vector<const JN*> on_path;
    static thread_local std::unordered_set<const JN*> on_set;
    if ((++g_clone_count % 2000000) == 0)
      std::fprintf(stderr, "[clone] count=%ld depth=%zu\n", g_clone_count, on_path.size());
    if (on_path.size() > 400000) {
      std::fprintf(stderr, "[clone] depth explosion at kind=%d count=%ld\n",
                   (int)node.kind, g_clone_count);
      std::abort();
    }
    if (on_set.count(&node)) {
      std::fprintf(stderr, "[clone] CYCLE at kind=%d depth=%zu count=%ld\n",
                   (int)node.kind, on_path.size(), g_clone_count);
      void* frames[32];
      int n = backtrace(frames, 32);
      char** syms = backtrace_symbols(frames, n);
      for (int i = 0; i < n && i < 12; ++i) std::fprintf(stderr, "  %s\n", syms[i]);
      std::free(syms);
      std::abort();
    }
    on_path.push_back(&node);
    on_set.insert(&node);
    NP out = clone_jn_impl(node);
    on_path.pop_back();
    on_set.erase(&node);
    return out;
  }
}

static NP clone_jn_impl(JN& node) {
  NP out = std::make_unique<JN>(node.kind);
  out->str = node.str;
  out->num = node.num;
  out->w = node.w;
  out->ee = node.ee;
  out->ekey = node.ekey;
  out->qs = node.qs;
  out->names = node.names;
  out->binding = node.binding;
  out->bindings = node.bindings;
  auto move_children = [&](JN& from, JN& to) {
    switch (from.kind) {
      case JK::Block: case JK::LocalDeclaration: case JK::Return: case JK::GenericFor:
        for (auto& child : from.list) to.list.push_back(child ? clone_jn(*child) : nullptr);
        if (from.kind == JK::GenericFor && from.a) to.a = clone_jn(*from.a);
        return;
      case JK::Call: case JK::MethodCall:
        if (from.a) to.a = clone_jn(*from.a);
        for (auto& child : from.list) to.list.push_back(child ? clone_jn(*child) : nullptr);
        return;
      case JK::Assignment:
        for (auto& child : from.list) to.list.push_back(child ? clone_jn(*child) : nullptr);
        for (auto& child : from.list2) to.list2.push_back(child ? clone_jn(*child) : nullptr);
        return;
      case JK::Table:
        for (auto& entry : from.list) {
          NP e = std::make_unique<JN>(JK::Entry);
          e->ekey = entry->ekey;
          if (entry->a) e->a = clone_jn(*entry->a);
          if (entry->b) e->b = clone_jn(*entry->b);
          to.list.push_back(std::move(e));
        }
        return;
      case JK::If:
        if (from.a) to.a = clone_jn(*from.a);
        if (from.b) to.b = clone_jn(*from.b);
        for (auto& clause : from.elifs)
          to.elifs.push_back({clause.first ? clone_jn(*clause.first) : nullptr,
                              clause.second ? clone_jn(*clause.second) : nullptr});
        if (from.els) to.els = clone_jn(*from.els);
        return;
      case JK::NumericFor:
        if (from.a) to.a = clone_jn(*from.a);
        if (from.b) to.b = clone_jn(*from.b);
        if (from.c) to.c = clone_jn(*from.c);
        if (from.d) to.d = clone_jn(*from.d);
        return;
      case JK::FunctionDeclaration: case JK::Binary: case JK::Index: case JK::While:
      case JK::Repeat:
        if (from.a) to.a = clone_jn(*from.a);
        if (from.b) to.b = clone_jn(*from.b);
        return;
      case JK::LocalFunction: case JK::Unary: case JK::Paren: case JK::Function:
      case JK::CallStatement: case JK::Do:
        if (from.a) to.a = clone_jn(*from.a);
        return;
      default:
        return;
    }
  };
  move_children(node, *out);
  return out;
}

NP map_children_jn(JN& node, const std::function<NP(JN*)>& map) {
  NP out = clone_jn(node);
  // Replace children in place using the same slot order.
  std::function<void(NP&)> replace = [&](NP& slot) {
    if (!slot) return;
    NP mapped = map(slot.get());
    slot = mapped ? std::move(mapped) : clone_jn(*slot);
    js::for_each_child(*slot, replace);
  };
  js::for_each_child(*out, replace);
  return out;
}

void walk_term(Term& term, const std::function<void(Term&)>& visit) {
  visit(term);
  if (term.a) walk_term(*term.a, visit);
  if (term.b) walk_term(*term.b, visit);
  for (auto& child : term.list) walk_term(child, visit);
  for (auto& child : term.list2) walk_term(child, visit);
}

}  // namespace lift
}  // namespace prometheus
