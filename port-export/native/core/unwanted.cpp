#include "unwanted.hpp"

#include "predicates.hpp"
#include "scope.hpp"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace prometheus {
namespace js {
namespace {

using Graveyard = std::vector<NP>;

// src/flow.js ao roles of the blocks nested in a statement (`ao.i`).
enum class Role { None, Chunk, Plain, Loop, Function };

struct SubBlock {
  JN* block;
  Role role;
};

std::vector<SubBlock> sub_blocks(JN& statement) {
  std::vector<SubBlock> out;
  auto add = [&](JN* block, Role role) {
    if (block) out.push_back(SubBlock{block, role});
  };
  switch (statement.kind) {
    case JK::Do: add(statement.a.get(), Role::Plain); break;
    case JK::While: add(statement.b.get(), Role::Loop); break;
    case JK::NumericFor: add(statement.d.get(), Role::Loop); break;
    case JK::GenericFor: add(statement.a.get(), Role::Loop); break;
    case JK::Repeat: add(statement.a.get(), Role::Loop); break;
    case JK::If:
      add(statement.b.get(), Role::Plain);
      for (auto& clause : statement.elifs) add(clause.second.get(), Role::Plain);
      add(statement.els.get(), Role::Plain);
      break;
    case JK::LocalFunction:
      if (statement.a) add(statement.a->a.get(), Role::Function);
      break;
    default:
      break;
  }
  return out;
}

// src/flow.js ao.m: the expressions a statement evaluates.
std::vector<JN*> values_of(JN& statement) {
  std::vector<JN*> out;
  auto take = [&](const std::vector<NP>& list) {
    for (const auto& value : list) out.push_back(value.get());
  };
  switch (statement.kind) {
    case JK::LocalDeclaration: case JK::Return: case JK::GenericFor: take(statement.list); break;
    case JK::Assignment: take(statement.list2); break;
    case JK::CallStatement: out.push_back(statement.a.get()); break;
    case JK::While: out.push_back(statement.a.get()); break;
    case JK::Repeat: out.push_back(statement.b.get()); break;
    case JK::NumericFor:
      out.push_back(statement.a.get());
      out.push_back(statement.b.get());
      out.push_back(statement.c.get());
      break;
    case JK::If:
      out.push_back(statement.a.get());
      for (auto& clause : statement.elifs) out.push_back(clause.first.get());
      break;
    default: break;
  }
  return out;
}

class Dead {
 public:
  Dead(JN& root, Facts& facts) : facts_(facts) {
    enter(root, Role::Chunk);
    // src/flow.js ao constructor: the reads of every binding that the chunk names.
    std::set<const Binding*> seen;
    for (const auto& entry : rn) {
      const Binding* binding = entry.first->binding;
      if (!binding || seen.count(binding)) continue;
      seen.insert(binding);
      for (JN* read : binding->reads) reads.insert(read);
    }
  }

  // Blocks in traversal order, the statements of each one, and the liveness state.
  std::vector<JN*> blocks;

  // Marks the statements that are live and removes the others. Returns the number removed.
  std::size_t sweep(Graveyard& retired) {
    std::set<JN*> live;
    std::set<const Binding*> visited;
    std::vector<JN*> work;

    auto mark = [&](JN* statement) {
      if (statement && live.insert(statement).second) work.push_back(statement);
    };
    auto statement_of = [&](JN* node) -> JN* {
      const auto found = rn.find(node);
      return found == rn.end() ? nullptr : found->second;
    };
    // src/flow.js ao.l: a live local makes its writers, mutators, and declaration live.
    auto live_binding = [&](const Binding* binding) {
      if (!binding || visited.count(binding) || !is_local(binding)) return;
      visited.insert(binding);
      for (JN* write : binding->writes) mark(statement_of(write));
      const auto mutated = mutations.find(binding);
      if (mutated != mutations.end()) {
        for (JN* statement : mutated->second) mark(statement);
      }
      const auto declared = declarer.find(binding);
      if (declared != declarer.end()) mark(declared->second);
    };
    // src/flow.js ao.m: break and continue inside a loop body (through if and do only).
    std::function<void(JN&)> mark_jumps = [&](JN& block) {
      for (auto& statement : block.list) {
        JN& s = *statement;
        if (s.kind == JK::Break || s.kind == JK::Continue) mark(&s);
        if (s.kind == JK::If || s.kind == JK::Do) {
          for (const SubBlock& sub : sub_blocks(s)) mark_jumps(*sub.block);
        }
      }
    };

    for (JN* seed : seeds()) mark(seed);
    while (!work.empty()) {
      JN* s = work.back();
      work.pop_back();
      // src/flow.js ao.q: the locals this statement reads.
      for (const Binding* binding : locals_read(*s)) live_binding(binding);
      // Enclosing statements of live blocks are live, up to the function or chunk.
      auto holding = holder.find(s);
      JN* block = holding == holder.end() ? nullptr : holding->second;
      while (block) {
        const auto owning = owner.find(block);
        if (owning == owner.end() || !owning->second) break;
        mark(owning->second);
        const auto up = holder.find(owning->second);
        block = up == holder.end() ? nullptr : up->second;
      }
      for (const SubBlock& sub : sub_blocks(*s)) {
        if (sub.role == Role::Loop) mark_jumps(*sub.block);
      }
      const auto owned_nodes = owned.find(s);
      if (owned_nodes != owned.end()) {
        for (JN* node : owned_nodes->second) {
          if (node->kind != JK::Function || !node->a || node->a->list.empty()) continue;
          std::vector<JN*> returns;
          tail_returns(*node->a, returns);
          for (JN* ret : returns) mark(ret);
        }
      }
    }

    std::size_t removed = 0;
    for (JN* block : blocks) {
      auto& list = block->list;
      const std::size_t before = list.size();
      std::vector<NP> kept;
      for (auto& statement : list) {
        if (live.count(statement.get())) {
          kept.push_back(std::move(statement));
        } else {
          retired.push_back(std::move(statement));
        }
      }
      list = std::move(kept);
      removed += before - list.size();
    }
    return removed;
  }

 private:
  Facts& facts_;
  std::map<JN*, JN*> holder;                       // statement -> its block
  std::map<JN*, JN*> owner;                        // block -> the statement that owns it
  std::map<JN*, Role> role;                        // block -> role
  std::map<const Binding*, JN*> declarer;          // binding -> declaring statement
  std::map<const Binding*, std::vector<JN*>> mutations;  // binding -> statements that mutate it
  std::map<JN*, JN*> rn;                           // Name node -> statement that owns it
  std::map<JN*, std::vector<JN*>> owned;           // statement -> nodes it owns (no nested blocks)
  std::set<const JN*> reads;                       // Name nodes that read a binding of the chunk

  void enter(JN& block, Role block_role) {
    blocks.push_back(&block);
    role[&block] = block_role;
    for (auto& statement : block.list) {
      JN& s = *statement;
      holder[&s] = &block;
      declare(s);
      claim(s);
      charge(s);
    }
  }

  Role role_in(JN& statement, JN* block) {
    for (const SubBlock& sub : sub_blocks(statement)) {
      if (sub.block == block) return sub.role;
    }
    return Role::Plain;
  }

  void declare(JN& s) {
    auto bind = [&](const Binding* binding) {
      if (binding) declarer[binding] = &s;
    };
    switch (s.kind) {
      case JK::LocalDeclaration: case JK::GenericFor:
        for (const Binding* binding : s.bindings) bind(binding);
        break;
      case JK::LocalFunction: case JK::NumericFor:
        bind(s.binding);
        break;
      default: break;
    }
  }

  // src/flow.js ao.claim: one walk per statement, stopping at nested blocks (entered separately).
  void claim(JN& statement) {
    std::vector<JN*> nodes;
    std::vector<JN*> stack{&statement};
    while (!stack.empty()) {
      JN* node = stack.back();
      stack.pop_back();
      if (!node) continue;
      if (node->kind == JK::Name) {
        rn[node] = &statement;
        nodes.push_back(node);
        continue;
      }
      if (node->kind == JK::Function) {
        nodes.push_back(node);
        for (const Binding* binding : node->bindings) {
          if (binding) declarer[binding] = &statement;
        }
        if (node->a) {
          owner[node->a.get()] = &statement;
          enter(*node->a, Role::Function);
        }
        continue;
      }
      if (node->kind == JK::Block) {
        owner[node] = &statement;
        enter(*node, role_in(statement, node));
        continue;
      }
      if (node->kind == JK::Call || node->kind == JK::MethodCall) nodes.push_back(node);
      for_each_child(*node, [&](NP& child) {
        if (child) stack.push_back(child.get());
      });
    }
    owned[&statement] = nodes;
  }

  // src/flow.js ao.charge: the locals each statement may mutate (through its targets, the bases
  // and arguments of its calls, and the cells a quiet call writes).
  void charge(JN& s) {
    auto add = [&](const Binding* binding) { mutations[binding].push_back(&s); };
    auto chain = [&](JN* expression) {
      if (!expression) return;
      for (const Binding* binding : alias_chain(expression, facts_)) add(binding);
    };
    if (s.kind == JK::Assignment) {
      for (const auto& target : s.list) {
        if (target && target->kind != JK::Name) chain(target.get());
      }
    }
    const auto nodes = owned.find(&s);
    if (nodes == owned.end()) return;
    for (JN* node : nodes->second) {
      if (node->kind != JK::Call && node->kind != JK::MethodCall) continue;
      if (node->kind == JK::MethodCall || (node->a && node->a->kind != JK::Name)) chain(node->a.get());
      for (const auto& arg : node->list) chain(arg.get());
      if (const auto cells = quiet_cells(node, facts_)) {
        for (const Binding* binding : *cells) add(binding);
      }
    }
  }

  // src/flow.js ao.n: the return is the last statement of a function body (through plain blocks).
  bool is_tail_return(JN& ret) {
    JN* current = &ret;
    for (int step = 0; step < 1000; ++step) {
      const auto holding = holder.find(current);
      if (holding == holder.end()) return false;
      JN* block = holding->second;
      if (block->list.empty() || block->list.back().get() != current) return false;
      const auto block_role = role.find(block);
      if (block_role == role.end()) return false;
      if (block_role->second == Role::Function) return true;
      if (block_role->second != Role::Plain) return false;
      const auto owning = owner.find(block);
      if (owning == owner.end() || !owning->second || owning->second == current) return false;
      current = owning->second;
    }
    return false;
  }

  // src/flow.js ao.o: the return statements that end a block (through trailing if and do).
  void tail_returns(JN& block, std::vector<JN*>& out) {
    if (block.list.empty()) return;
    JN* last = block.list.back().get();
    if (last->kind == JK::Return) {
      out.push_back(last);
      return;
    }
    if (last->kind == JK::If || last->kind == JK::Do) {
      for (const SubBlock& sub : sub_blocks(*last)) tail_returns(*sub.block, out);
    }
  }

  // src/flow.js ao.p: the statements with effects that are live without any reason.
  std::vector<JN*> seeds() {
    std::vector<JN*> out;
    for (JN* block : blocks) {
      for (auto& statement : block->list) {
        JN& e = *statement;
        // src/flow.js ao.p: goto, label, and function declarations are always live.
        if (e.kind == JK::FunctionDeclaration || e.kind == JK::Goto || e.kind == JK::Label) {
          out.push_back(&e);
          continue;
        }
        if (e.kind == JK::Break || e.kind == JK::Continue) continue;
        if (e.kind == JK::Return && !is_tail_return(e)) {
          out.push_back(&e);
          continue;
        }
        bool seeded = false;
        if (e.kind == JK::Assignment) {
          for (const auto& target : e.list) {
            if (target && !target_cells(target.get(), facts_)) {
              seeded = true;
              break;
            }
          }
        }
        if (!seeded) {
          for (JN* value : values_of(e)) {
            if (value && !quiet_cells(value, facts_)) {
              seeded = true;
              break;
            }
          }
        }
        if (!seeded && e.kind == JK::Assignment) {
          for (const auto& target : e.list) {
            if (target && target->kind == JK::Index && !expression_quiet(target.get(), facts_)) {
              seeded = true;
              break;
            }
          }
        }
        if (seeded) out.push_back(&e);
      }
    }
    return out;
  }

  // src/flow.js ao.q: the locals a statement reads (its own Name nodes that are reads).
  std::set<const Binding*> locals_read(JN& s) {
    std::set<const Binding*> out;
    const auto nodes = owned.find(&s);
    if (nodes == owned.end()) return out;
    for (JN* node : nodes->second) {
      if (node->kind != JK::Name || !node->binding) continue;
      if (is_local(node->binding) && reads.count(node)) out.insert(node->binding);
    }
    return out;
  }
};

}  // namespace

std::size_t remove_unwanted(JN& chunk, Facts& facts) {
  Dead dead(chunk, facts);
  Graveyard retired;
  return dead.sweep(retired);
}

}  // namespace js
}  // namespace prometheus
