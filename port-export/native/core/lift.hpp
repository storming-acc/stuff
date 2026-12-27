#pragma once

// Port of the devirtualizer: src/flow.js modules ac (VmRef IR), ab (intervals), ad (CFG
// partition), ae (liveness/union-find), af (dominators), ag (structurer), block-plan.js and ah
// (the lifter `tn`), plus am (the 04-lift step). detect::Result supplies the instances.

#include "detect.hpp"
#include "js_ast.hpp"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace prometheus {
namespace engine {
class Context;
}

namespace lift {

using js::Binding;
using js::JN;
using js::JK;
using js::NP;
using js::S;

// ---------------------------------------------------------------------------------------------
// IR terms (flow.js ac): an expression tree mixing source clones with register references.
// `m` (ac) lowers source expressions into these; the lifter renders them back to JN.
// ---------------------------------------------------------------------------------------------

struct Term {
  enum class K { Node, Ref, Live };
  K k = K::Node;

  // Node payload (kind is the source/JS kind).
  JK kind = JK::Nil;
  S str;                 // Name, String value, method
  double num = 0;        // Number
  S op;                  // Binary/Unary operator
  bool boolean = false;  // True/False
  const JN* raw = nullptr;  // opaque source node (unmapped kinds)

  // Children. `a`/`b` mirror JN's slots (base/index, lhs/rhs, argument, expression).
  std::unique_ptr<Term> a, b;
  std::vector<Term> list;   // call args, list children, table entry values, statements
  std::vector<Term> list2;  // table entry keys (parallel; empty = item entries)
  std::vector<bool> keyed;  // table entry ekey flags (parallel to list/list2)

  Binding* binding = nullptr;  // Name: the resolved binding (JS clones keep it)
  bool w = false;              // Function: trailing vararg
  std::vector<S> params;       // Function params (strings, copied as-is)
  JN* body = nullptr;          // Function body (kept as the source block)

  // Ref / Live payload.
  long index = 0, slot = 0;  // Ref: the defining statement and target slot
  std::string reg;           // Live: the register name ("r3", "s2")
  bool truncated = false;    // the source Paren was dropped while lowering

  static Term make_ref(long index, long slot) {
    Term t;
    t.k = K::Ref;
    t.index = index;
    t.slot = slot;
    return t;
  }
  static Term make_live(const std::string& reg) {
    Term t;
    t.k = K::Live;
    t.reg = reg;
    return t;
  }
};

using TermPtr = std::unique_ptr<Term>;

// flow.js ac.Hr with a JN->JN mapper (the lifter's generic renderer fallback).
NP map_children_jn(JN& node, const std::function<NP(JN*)>& map);
// Deep clone of a source node (children cloned, scalars copied, bindings kept).
NP clone_jn(JN& node);
// Walk a term tree like flow.js forEachChild over the duck-typed objects.
void walk_term(Term& term, const std::function<void(Term&)>& visit);

// ---------------------------------------------------------------------------------------------
// IR statements and lowered blocks (flow.js ac.Xr / ad)
// ---------------------------------------------------------------------------------------------

struct Target {
  std::string reg;  // register assignment target ("" when the target is a store)
  TermPtr node;  // store target (Index/Name clone), null for register targets
  bool is_reg() const { return !reg.empty(); }
};

struct IRStmt {
  long index = 0;
  std::vector<Target> targets;
  std::vector<TermPtr> exprs;
  bool ordered = false;
  JN* source = nullptr;
};

// flow.js ac.Xr result for one block (the `leaf` is the dispatch interval, whose id is the
// bytecode state id assigned by ab.Wr).
struct Lowered {
  long id = -1;              // the interval's state id (-1 = unassigned/dead)
  JN* statements = nullptr;  // the interval's statement Block
  std::vector<IRStmt> ir;
  std::set<std::string> ue;      // registers read but not written here (live-in)
  std::set<std::string> written;
  std::vector<JN*> unsupported;
  // the last write of the dispatch state: (statement, slot), or (-1, -1)
  std::pair<long, long> exit{-1, -1};
};

// flow.js ad: one basic block of the partitioned graph.
struct Block {
  long id = -1;  // the leaf Block's id (-1 for statements without one)
  JN* leaf = nullptr;
  std::vector<IRStmt> statements;
  struct Term_ {
    std::string kind = "unknown";  // goto/return/branch/guarded/unknown
    long target = 0;               // goto/branch targets (block ids)
    long h = -1;                   // branch false-target (-1 = none)
    const Term* condition = nullptr;
    long exit_stmt = -1;           // source statement index of the exit assignment
    long index = -1;
  };
  Term_ terminator;
  std::vector<Block*> successors, predecessors;
  std::set<std::string> ue, written, def, use, Ze, ve;  // flow.js ue/written + liveness
  std::map<std::string, std::string> Je;      // "stmt.slot" -> cell token (at())
  std::map<std::string, std::string> os;      // in-map of cell tokens (after at())
  bool placed = false;
};

// flow.js ad.Jr result.
struct Graph {
  detect::Instance* vm = nullptr;
  std::map<long, Block*> blocks;
  // closure sites: id -> [ {arity, vararg, call} ... ]
  struct Site {
    long arity = 0;
    bool vararg = false;
    JN* call = nullptr;
  };
  std::map<long, std::vector<Site>> sites;
  std::set<long> dead;
  std::vector<std::pair<long, std::string>> conflicts;
  std::vector<std::pair<long, long>> missing;  // (from, to); from -1 = null
  std::vector<Block*> unsupported, unknown;
  // flow.js ad function regions
  struct Region {
    long id = 0;
    std::string kind = "main";  // main/closure
    long arity = 0;
    bool vararg = false;
    JN* call = nullptr;               // the closure site call (null for main)
    std::vector<const Site*> site_list;
    Block* entry = nullptr;
    std::set<long> members;
    std::vector<Block*> blocks;  // post-order
    std::set<std::string> live_out;  // flow.js block.ve
  };
  std::vector<Region> functions;
  std::map<long, long> owner;                    // block id -> function id
  std::vector<std::pair<long, long>> shared;     // (block, [fn, fn])
  std::vector<long> orphans;
  std::vector<IRStmt> dead_stmts;  // unsupported statements kept for diagnostics
};

// flow.js ad.Jr: partition the lowered VM into blocks and function regions.
Graph partition(detect::Instance& vm);

// ---------------------------------------------------------------------------------------------
// Domination, liveness, structurer (af / ae / ag): the helpers are file-local to lift_ir.cpp;
// only the structurer entry point is exposed.

// flow.js ag.ts: the structured region tree for one function of the graph.
struct Region_ {
  std::string kind;  // seq/if/while/repeat/loop/break/continue/goto/labelled/block/return/raw
  Block* block = nullptr;
  Block* header = nullptr;   // while/if source block; Se() label source
  Block* latch = nullptr;    // repeat latch
  const Term* condition = nullptr;
  bool negate = false;
  bool nt = false;           // while: the header also returns
  long target = -1;          // goto target / labelled id
  long id = -1;              // labelled id
  std::vector<std::unique_ptr<Region_>> items;   // seq/labelled children
  std::unique_ptr<Region_> then_, else_, body, region;
};

// flow.js ag: the structurer's per-function output.
struct Structure {
  Graph* graph = nullptr;
  std::unique_ptr<Region_> region;
  std::set<long> labels;
  // (kind, complete JSON object as flow.js JSON.stringify produces it)
  std::vector<std::pair<std::string, std::string>> warnings;
  std::vector<long> unplaced;
  struct Loop {
    Block* header = nullptr;
    Block* follow = nullptr;
    std::vector<Block*> latches;
    std::set<Block*> members;
    std::vector<std::pair<Block*, Block*>> exits;
  };
  std::map<Block*, std::shared_ptr<Loop>> loops;  // keyed by header block
  std::map<const Block*, const Block*> dom_idom;
  std::map<const Block*, const Block*> vi_idom;   // reverse-graph idom (EXIT-rooted)
  std::map<const Block*, long> dom_index;
};

// flow.js ag.ts for one function region of the graph.
Structure structure_region(Graph& graph, const Graph::Region& region);

// flow.js ae.et/ns: the live-range and definition key builders.
std::string live_key(Block* block, const std::string& reg);
std::string def_key(Block* block, long stmt, long slot);

// flow.js ac.w/ac.x: the expression a (statement, slot) pair points at, and a Ref's definition.
const Term* stmt_expr(const IRStmt& stmt, long slot);
const Term* definition(const std::vector<IRStmt>& stmts, const Term* term);

// flow.js ae.es over one region's blocks (the lifter's `webs`).
struct UnionFind {
  std::map<std::string, std::string> parent;
  std::string find(const std::string& x);
  void unite(const std::string& a, const std::string& b);
};
UnionFind region_ranges(const std::vector<Block*>& blocks, const std::set<long>& members);

// ---------------------------------------------------------------------------------------------
// block-plan.js
// ---------------------------------------------------------------------------------------------

struct Planner {
  Block* block = nullptr;
  std::vector<long> active;
  // per-statement Ref terms and Live register names (indexed by statement)
  const std::vector<std::vector<const Term*>>* references = nullptr;
  const std::vector<std::set<std::string>>* live_reads = nullptr;
  std::vector<const Term*> exit_refs;
  std::function<long(const std::string&)> last_write;
  std::set<const Target*> live_out;

  struct Plan {
    std::vector<long> active;  // the statements considered (flow.js `ab`)
    std::map<const Target*, long> counts;
    std::set<long> drop;
    std::set<const Target*> materialized;
    std::set<const Target*> conflicts;
  };
  // flow.js createPlanner(...)(forced)
  Plan plan(const std::set<const Target*>& forced) const;
};

// ---------------------------------------------------------------------------------------------
// ah: the lifter
// ---------------------------------------------------------------------------------------------

struct LiftOptions {
  JN* varargs = nullptr;  // the wrapper's vararg argument (flow.js am.t)
  long counter = 0;
};

struct LiftResult {
  NP body;  // the lifted function body Block
  std::vector<S> params;
  bool w = false;
  std::vector<std::pair<std::string, std::string>> warnings;  // kind, JSON-ish detail
  long counter = 0;
};

// flow.js ah.tn: lift one instance against its partitioned graph.
LiftResult lift_instance(detect::Instance& vm, Graph& graph, LiftOptions options);

// ---------------------------------------------------------------------------------------------
// am: the 04-lift step
// ---------------------------------------------------------------------------------------------

// flow.js am.run: the devirtualization rounds plus the clean-up notes/bumps.
void devirtualize(engine::Context& ctx);

}  // namespace lift
}  // namespace prometheus
