#include "detect.hpp"

#include "builders.hpp"

#include <algorithm>
#include <deque>
#include <functional>
#include <optional>
#include <type_traits>

namespace prometheus {
namespace detect {

// flow.js `j`: the binding of an unparenthesised Name (declared in the header).
const Binding* de(const JN* node);

namespace {

using js::Binding;
using js::JK;
using js::JN;
using js::NP;
using js::S;

// Defined below (flow.js `ah`); declared here for helper_names().
const Binding* bound_name(JN* node, const std::map<JN*, JN*>& parents);

// ---- walker with JavaScript-faithful parent edges --------------------------------------------
// flow.js parents map the child of a table entry to the Entry object and the child of an elseif
// clause to the clause object; neither is a node, so the chain stops there. The Entry itself is a
// node here, but it is never entered — children of an entry point at it, exactly like the
// reference, and clauses hand out a null parent (every consumer treats both the same way).

template <class F>
void walk_parents(JN& node, F&& enter, JN* parent = nullptr) {
  // A bool-returning visitor mirrors walk(): false prunes the node's children.
  if constexpr (std::is_invocable_r_v<bool, F, JN*, JN*>) {
    if (!enter(&node, parent)) return;
  } else {
    enter(&node, parent);
  }
  auto each = [&](std::vector<NP>& list) {
    for (auto& child : list) walk_parents(*child, enter, &node);
  };
  switch (node.kind) {
    case JK::Block: case JK::LocalDeclaration: case JK::Return:
      each(node.list);
      return;
    case JK::GenericFor:
      each(node.list);
      if (node.a) walk_parents(*node.a, enter, &node);
      return;
    case JK::Call: case JK::MethodCall:
      if (node.a) walk_parents(*node.a, enter, &node);
      each(node.list);
      return;
    case JK::Assignment:
      each(node.list);
      for (auto& child : node.list2) walk_parents(*child, enter, &node);
      return;
    case JK::Table:
      for (auto& entry : node.list) {
        if (entry->a) walk_parents(*entry->a, enter, entry.get());
        if (entry->b) walk_parents(*entry->b, enter, entry.get());
      }
      return;
    case JK::If:
      if (node.a) walk_parents(*node.a, enter, &node);
      if (node.b) walk_parents(*node.b, enter, &node);
      for (auto& clause : node.elifs) {
        if (clause.first) walk_parents(*clause.first, enter, nullptr);
        if (clause.second) walk_parents(*clause.second, enter, nullptr);
      }
      if (node.els) walk_parents(*node.els, enter, &node);
      return;
    case JK::NumericFor:
      if (node.a) walk_parents(*node.a, enter, &node);
      if (node.b) walk_parents(*node.b, enter, &node);
      if (node.c) walk_parents(*node.c, enter, &node);
      if (node.d) walk_parents(*node.d, enter, &node);
      return;
    case JK::FunctionDeclaration: case JK::Binary: case JK::Index: case JK::While: case JK::Repeat:
      if (node.a) walk_parents(*node.a, enter, &node);
      if (node.b) walk_parents(*node.b, enter, &node);
      return;
    case JK::LocalFunction: case JK::Unary: case JK::Paren: case JK::Function:
    case JK::CallStatement: case JK::Do:
      if (node.a) walk_parents(*node.a, enter, &node);
      return;
    default:
      return;
  }
}

// flow.js `m` collect(): writes and moves, plus the parent map and function list.
Collect collect_impl(JN& chunk, std::map<JN*, JN*>& parents, std::vector<JN*>& functions) {
  Collect out;
  auto add = [&](const Binding* target, JN* value) {
    if (!target) return;
    out.writes[target].push_back(value);
    const Binding* source = value ? de(value) : nullptr;
    if (!source) return;
    out.moves[source].push_back(target);
  };
  walk_parents(chunk, [&](JN* node, JN* parent) {
    if (parent) parents[node] = parent;
    switch (node->kind) {
      case JK::Function:
        functions.push_back(node);
        break;
      case JK::Assignment: {
        const bool same = node->list.size() == node->list2.size();
        for (std::size_t i = 0; i < node->list.size(); ++i) {
          add(de(node->list[i].get()), same ? node->list2[i].get() : nullptr);
        }
        return;
      }
      case JK::LocalDeclaration: {
        if (node->list.empty()) return;
        const bool same = node->names.size() == node->list.size();
        for (std::size_t i = 0; i < node->bindings.size(); ++i) {
          add(node->bindings[i], same && i < node->list.size() ? node->list[i].get() : nullptr);
        }
        return;
      }
      case JK::LocalFunction:
        add(node->binding, node->a.get());
        return;
      case JK::NumericFor:
        add(node->binding, nullptr);
        return;
      case JK::GenericFor:
        for (const Binding* binding : node->bindings) add(binding, nullptr);
        return;
      default:
        return;
    }
  });
  return out;
}

// flow.js `n`: the set of bindings a source binding's value reaches through moves, cached on the
// Collect like the reference's b.carriers.
const std::set<const Binding*>* carriers_of(const Binding* source, Collect& state) {
  if (!source) return nullptr;
  const auto cached = state.carriers.find(source);
  if (cached != state.carriers.end()) return &cached->second;
  std::set<const Binding*> set;
  set.insert(source);
  std::vector<const Binding*> stack{source};
  while (!stack.empty()) {
    const Binding* current = stack.back();
    stack.pop_back();
    const auto moves = state.moves.find(current);
    if (moves == state.moves.end()) continue;
    for (const Binding* next : moves->second) {
      if (next && set.insert(next).second) stack.push_back(next);
    }
  }
  return &state.carriers.emplace(source, std::move(set)).first->second;
}

// flow.js `o`: the source binding's value reaches the node's binding.
bool reaches(const Binding* node_binding, const Binding* source, Collect& state) {
  if (!node_binding) return false;
  if (node_binding == source) return true;
  const std::set<const Binding*>* set = carriers_of(source, state);
  return set && set->count(node_binding) > 0;
}

// flow.js `s`: whether the node's value, following writes, is eventually of the given kind.
bool writes_kind(const JN* node, JK kind, Collect* state, std::set<const Binding*>& seen) {
  const JN* plain = js::unparen(node);
  if (!plain) return false;
  if (plain->kind == kind) return true;
  const Binding* binding = plain->binding;
  if (!binding || !state || seen.count(binding)) return false;
  seen.insert(binding);
  const auto writes = state->writes.find(binding);
  if (writes == state->writes.end()) return false;
  for (JN* value : writes->second) {
    if (value && writes_kind(value, kind, state, seen)) return true;
  }
  return false;
}

// flow.js `t`: follow a chain of single-move, single-write steps (reads must stay at one).
const Binding* follow_moves(const Binding* binding, Collect& state) {
  const Binding* current = binding;
  for (int step = 0; step < 8 && current && current->reads.size() == 1; ++step) {
    const auto moves = state.moves.find(current);
    if (moves == state.moves.end() || moves->second.size() != 1) break;
    const Binding* target = moves->second[0];
    const auto writes = state.writes.find(target);
    if (writes == state.writes.end() || writes->second.size() != 1 || !writes->second[0]) break;
    current = target;
  }
  return current;
}

// flow.js `u`: follow a chain of single-write steps.
const Binding* follow_writes(const Binding* binding, Collect& state) {
  const Binding* current = binding;
  for (int step = 0; step < 8 && current; ++step) {
    const auto writes = state.writes.find(current);
    if (writes == state.writes.end() || writes->second.size() != 1 || !writes->second[0]) break;
    const Binding* next = de(writes->second[0]);
    if (!next || next == current) break;
    current = next;
  }
  return current;
}

// flow.js `v`: the role table used to classify the wrapper's arguments.
const std::vector<std::pair<std::string, std::vector<std::string>>> kRoleTable = {
    {"env", {"getfenv", "_ENV", "getfenv2"}},
    {"unpack", {"unpack"}},
    {"newproxy", {"newproxy"}},
    {"setmetatable", {"setmetatable"}},
    {"getmetatable", {"getmetatable"}},
    {"select", {"select"}},
};

// flow.js `w`: the global names a value expression mentions.
std::set<S> globals_in(const JN* root) {
  std::set<S> out;
  js::walk(*const_cast<JN*>(root), [&](JN* node, js::WalkEdge*) {
    if (node->kind == JK::Name && node->binding &&
        node->binding->kind == Binding::Kind::Global) {
      out.insert(node->str);
    }
  });
  return out;
}

// flow.js `x`: classify a value expression by the globals it mentions.
std::string classify_value(const JN* node) {
  const JN* plain = js::unparen(node);
  if (!plain) return std::string();
  if (plain->kind == JK::Table) return "varargs";
  const std::set<S> globals = globals_in(plain);
  for (const auto& role : kRoleTable) {
    for (const std::string& name : role.second) {
      if (globals.count(S(name.begin(), name.end()))) return role.first;
    }
  }
  return globals.count(u"table") ? "unpack" : std::string();
}

// flow.js `y`: classify a value expression, following single-assignment writes.
std::string classify_through_writes(const JN* node, Collect& state) {
  std::string role = classify_value(node);
  if (!role.empty()) return role;
  const Binding* start = de(js::unparen(node));
  if (!start) return std::string();
  std::set<const Binding*> seen{start};
  std::deque<const Binding*> queue{start};
  while (!queue.empty()) {
    const Binding* current = queue.front();
    queue.pop_front();
    const auto writes = state.writes.find(current);
    if (writes == state.writes.end()) continue;
    for (auto it = writes->second.rbegin(); it != writes->second.rend(); ++it) {
      JN* value = *it;
      if (!value) continue;
      role = classify_value(value);
      if (!role.empty()) return role;
      const Binding* next = de(value);
      if (next && seen.insert(next).second) queue.push_back(next);
    }
  }
  return std::string();
}

// flow.js `z`: the function's body mentions `...` (stopping at nested functions).
bool uses_vararg(const JN* fn) {
  if (!fn || fn->kind != JK::Function || !fn->w || !fn->a) return false;
  bool found = false;
  std::function<void(JN&)> visit = [&](JN& node) {
    if (found) return;
    if (node.kind == JK::Function) return;
    if (node.kind == JK::Vararg) {
      found = true;
      return;
    }
    js::for_each_child(node, [&](NP& child) { visit(*child); });
  };
  visit(*fn->a);
  return found;
}

// flow.js `aa`: a table constructor with an item entry that is `...`.
bool vararg_table(const JN* node) {
  const JN* plain = js::unparen(node);
  if (!plain || plain->kind != JK::Table) return false;
  for (const auto& entry : plain->list) {
    if (entry->ekey) continue;
    if (entry->b && js::unparen(entry->b.get())->kind == JK::Vararg) return true;
  }
  return false;
}

// flow.js `ab`: build the VmDesc for a 4-parameter dispatcher, or null.
VmDesc build_container(JN* fn, Collect& state) {
  VmDesc out;
  if (!fn || fn->kind != JK::Function || uses_vararg(fn) || fn->names.size() != 4 ||
      fn->bindings.size() != 4 || !fn->a) {
    return VmDesc{};
  }
  const std::vector<NP>& statements = fn->a->list;
  if (statements.size() < 2) return VmDesc{};
  std::set<const Binding*> state_names{fn->bindings[0]};
  const auto moves = state.moves.find(fn->bindings[0]);
  if (moves != state.moves.end()) {
    for (const Binding* target : moves->second) state_names.insert(target);
  }
  long dispatch_index = -1;
  for (std::size_t i = 0; i < statements.size(); ++i) {
    JN& statement = *statements[i];
    if (statement.kind == JK::While && state_names.count(de(statement.a.get()))) {
      dispatch_index = static_cast<long>(i);
      break;
    }
  }
  if (dispatch_index < 0) return VmDesc{};
  const Binding* pos = de(statements[static_cast<std::size_t>(dispatch_index)]->a.get());
  std::set<const Binding*> initialised;
  std::vector<const Binding*> registers;
  const Binding* spill = nullptr;
  for (long i = 0; i < dispatch_index; ++i) {
    JN& statement = *statements[static_cast<std::size_t>(i)];
    if (statement.kind == JK::LocalDeclaration) {
      for (std::size_t j = 0; j < statement.bindings.size(); ++j) {
        const Binding* binding = statement.bindings[j];
        initialised.insert(binding);
        const JN* value = j < statement.list.size() ? js::unparen(statement.list[j].get()) : nullptr;
        if (value && value->kind == JK::Table) spill = binding;
        else registers.push_back(binding);
      }
      continue;
    }
    if (statement.kind == JK::Assignment) {
      if (statement.list.size() != statement.list2.size()) return VmDesc{};
      for (std::size_t j = 0; j < statement.list.size(); ++j) {
        const Binding* target = de(statement.list[j].get());
        if (!target || !initialised.count(target)) return VmDesc{};
        const JN* value = js::unparen(statement.list2[j].get());
        if (value && value->kind == JK::Table) spill = target;
      }
      continue;
    }
    return VmDesc{};
  }
  JN& last = *statements.back();
  if (last.kind != JK::Return || last.list.size() != 1) return VmDesc{};
  const JN* call = js::unparen(last.list[0].get());
  if (!call || call->kind != JK::Call || call->list.size() != 1) return VmDesc{};
  const Binding* Fn = de(call->a.get());
  const Binding* Yt = de(call->list[0].get());
  if (!Fn || !Yt) return VmDesc{};
  out.fn = fn;
  out.dispatch = statements[static_cast<std::size_t>(dispatch_index)].get();
  out.pos = pos;
  out.spill = spill;
  out.Fn = Fn;
  out.Yt = Yt;
  out.args = follow_moves(fn->bindings[1], state);
  out.upvals = follow_moves(fn->bindings[2], state);
  out.qn = follow_moves(fn->bindings[3], state);
  for (const Binding* register_binding : registers) {
    if (register_binding == spill || register_binding == out.args ||
        register_binding == out.upvals || register_binding == out.qn) {
      continue;
    }
    out.registers.push_back(register_binding);
  }
  return out;
}

// flow.js `ac`: the 2-parameter closure creator. `container_name` is the container's binding.
CreatorInfo build_creator(JN* fn, const Binding* container_name, Collect& state) {
  CreatorInfo out;
  if (!fn || fn->kind != JK::Function || uses_vararg(fn) || fn->names.size() != 2 ||
      fn->bindings.size() != 2 || !fn->a) {
    return out;
  }
  const Binding* g = fn->bindings[0];
  const Binding* h = fn->bindings[1];
  // First pass: the inner function whose final call carries the container and both parameters.
  JN* inner = nullptr;
  const JN* table = nullptr;
  walk_parents(*fn->a, [&](JN* node, JN*) -> bool {
    if (node->kind != JK::Function || !node->a) return true;
    const std::vector<NP>& statements = node->a->list;
    if (statements.empty()) return true;
    JN& last = *statements.back();
    if (last.kind != JK::Return || last.list.size() != 1) return true;
    const JN* call = js::unparen(last.list[0].get());
    if (!call || call->kind != JK::Call || call->list.size() != 4) return true;
    std::set<const Binding*> seen;
    if (!carries_value(call->a.get(), container_name, state)) return true;
    if (!carries_value(call->list[0].get(), g, state)) return true;
    if (!carries_value(call->list[2].get(), h, state)) return true;
    if (!writes_kind(call->list[1].get(), JK::Table, &state, seen)) return true;
    inner = node;
    table = call->list[1].get();
    return false;
  });
  if (!inner) return out;
  // Second pass: the first one-argument call whose argument is carried by the second parameter.
  const Binding* env_binding = nullptr;
  bool found_env = false;
  walk_parents(*fn->a, [&](JN* node, JN*) -> bool {
    if (found_env) return false;
    if (node->kind != JK::Call || node->list.size() != 1) return true;
    if (!carries_value(node->list[0].get(), h, state)) return false;
    env_binding = de(node->a.get());
    found_env = true;
    return false;
  });
  out.fn = fn;
  out.arity = static_cast<long>(inner->names.size());
  out.vararg = vararg_table(table);
  out._e = env_binding;
  return out;
}

// flow.js `ad`: the zero-parameter counter function (allocation bookkeeping).
struct CounterInfo {
  const Binding* counter = nullptr;
  const Binding* refs = nullptr;
};

std::optional<CounterInfo> build_counter(JN* fn) {
  if (!fn || fn->kind != JK::Function || uses_vararg(fn) || !fn->names.empty() || !fn->a) {
    return std::nullopt;
  }
  const std::vector<NP>& statements = fn->a->list;
  if (statements.size() != 3) return std::nullopt;
  JN& first = *statements[0];
  JN& second = *statements[1];
  JN& third = *statements[2];
  if (first.kind != JK::Assignment || first.list.size() != 1) return std::nullopt;
  const Binding* counter = de(first.list[0].get());
  if (!counter) return std::nullopt;
  const JN* sum = js::unparen(first.list2[0].get());
  if (!sum || sum->kind != JK::Binary || sum->str != u"+" ||
      (de(sum->a.get()) != counter && de(sum->b.get()) != counter)) {
    return std::nullopt;
  }
  if (second.kind != JK::Assignment || second.list.size() != 1) return std::nullopt;
  const JN* target = js::unparen(second.list[0].get());
  if (!target || target->kind != JK::Index || de(target->b.get()) != counter) return std::nullopt;
  const Binding* refs = de(target->a.get());
  if (!refs || third.kind != JK::Return || third.list.empty() ||
      de(third.list[0].get()) != counter) {
    return std::nullopt;
  }
  return CounterInfo{counter, refs};
}

// flow.js `ae`: the sibling table cleared with the same keys as the refs table.
const Binding* find_refs_table(JN* wrapper, const Binding* refs, Collect& state) {
  struct NilWrite {
    const Binding* base;
    const Binding* key;
  };
  std::vector<NilWrite> nil_writes;
  walk_parents(*wrapper, [&](JN* node, JN*) {
    if (node->kind != JK::Assignment || node->list.empty()) return;
    bool all_nil = true;
    for (const auto& value : node->list2) {
      if (js::unparen(value.get())->kind != JK::Nil) {
        all_nil = false;
        break;
      }
    }
    if (!all_nil) return;
    for (const auto& target : node->list) {
      const JN* plain = js::unparen(target.get());
      if (!plain || plain->kind != JK::Index) continue;
      const Binding* base = follow_writes(de(plain->a.get()), state);
      const Binding* key = de(plain->b.get());
      if (base && key) nil_writes.push_back({base, key});
    }
  });
  std::set<const Binding*> keys;
  for (const NilWrite& write : nil_writes) {
    if (write.base == refs) keys.insert(write.key);
  }
  for (const NilWrite& write : nil_writes) {
    if (write.base != refs && keys.count(write.key)) return write.base;
  }
  return nullptr;
}

// flow.js `af`: the names of the non-creator functions that write through the refs predicate.
std::vector<const Binding*> helper_names(const std::vector<JN*>& candidates,
                                         const std::function<bool(const JN*)>& refs_predicate,
                                         const std::map<JN*, JN*>& parents) {
  std::vector<const Binding*> order;
  std::set<const Binding*> seen;
  for (JN* fn : candidates) {
    if (!fn || !fn->a) continue;
    bool writes_refs = false;
    walk_parents(*fn->a, [&](JN* node, JN*) {
      if (node->kind != JK::Assignment) return;
      for (const auto& target : node->list) {
        const JN* plain = js::unparen(target.get());
        if (plain && plain->kind == JK::Index && refs_predicate(plain->a.get())) writes_refs = true;
      }
    });
    if (!writes_refs) continue;
    const Binding* name = bound_name(fn, parents);
    if (name && seen.insert(name).second) order.push_back(name);
  }
  return order;
}

// ---- flow.js ag/ah/ai/aj/ak/al: parent-chain lookups -----------------------------------------

struct NodeParent {
  JN* node = nullptr;
  JN* parent = nullptr;
};

NodeParent strip_parens_up(JN* node, const std::map<JN*, JN*>& parents) {
  JN* current = node;
  auto found = parents.find(current);
  JN* parent = found != parents.end() ? found->second : nullptr;
  while (parent && parent->kind == JK::Paren) {
    current = parent;
    found = parents.find(current);
    parent = found != parents.end() ? found->second : nullptr;
  }
  return {current, parent};
}

// flow.js `ah`: the binding the node is assigned to, if the parent is an assignment form.
const Binding* bound_name(JN* node, const std::map<JN*, JN*>& parents) {
  const NodeParent up = strip_parens_up(node, parents);
  JN* parent = up.parent;
  if (!parent) return nullptr;
  if (parent->kind == JK::Assignment) {
    for (std::size_t i = 0; i < parent->list2.size(); ++i) {
      if (parent->list2[i].get() == up.node) {
        return i < parent->list.size() ? de(parent->list[i].get()) : nullptr;
      }
    }
    return nullptr;
  }
  if (parent->kind == JK::LocalDeclaration) {
    for (std::size_t i = 0; i < parent->list.size(); ++i) {
      if (parent->list[i].get() == up.node) {
        return i < parent->bindings.size() ? parent->bindings[i] : nullptr;
      }
    }
    return nullptr;
  }
  if (parent->kind == JK::LocalFunction) return parent->binding;
  return nullptr;
}

// flow.js `ai`: the innermost Function ancestor.
JN* enclosing_function(JN* node, const std::map<JN*, JN*>& parents) {
  auto found = parents.find(node);
  JN* parent = found != parents.end() ? found->second : nullptr;
  while (parent) {
    if (parent->kind == JK::Function) return parent;
    found = parents.find(parent);
    parent = found != parents.end() ? found->second : nullptr;
  }
  return nullptr;
}

// flow.js `aj`: every node of the subtree.
std::set<JN*> subtree_nodes(JN* root) {
  std::set<JN*> out;
  walk_parents(*root, [&](JN* node, JN*) {
    out.insert(node);
  });
  return out;
}

// flow.js `ak`: the Functions inside `root` except `skip` (which is not descended into) and
// except `root` itself.
std::vector<JN*> inner_functions(JN* root, JN* skip) {
  std::vector<JN*> out;
  walk_parents(*root, [&](JN* node, JN*) -> bool {
    if (node == skip) return false;
    if (node->kind == JK::Function && node != root) out.push_back(node);
    return true;
  });
  return out;
}

struct BlockPos {
  JN* block = nullptr;
  long index = -1;
};

// flow.js `al`: the statement position of a direct block child.
std::optional<BlockPos> statement_position(JN* node, const std::map<JN*, JN*>& parents) {
  JN* current = node;
  auto found = parents.find(current);
  JN* parent = found != parents.end() ? found->second : nullptr;
  while (parent && parent->kind != JK::Block) {
    current = parent;
    found = parents.find(current);
    parent = found != parents.end() ? found->second : nullptr;
  }
  if (!parent) return std::nullopt;
  for (std::size_t i = 0; i < parent->list.size(); ++i) {
    if (parent->list[i].get() == current) {
      return BlockPos{parent, static_cast<long>(i)};
    }
  }
  return std::nullopt;
}

// flow.js `am`: no write of `binding` strictly between the two positions of the same block.
bool ordered_between(const BlockPos& start, const BlockPos& read, const Binding* binding,
                     const std::map<JN*, JN*>& parents) {
  if (!start.block || start.block != read.block || read.index <= start.index) return false;
  if (binding) {
    for (JN* write : binding->writes) {
      const auto position = statement_position(write, parents);
      if (position && position->block == start.block && position->index > start.index &&
          position->index < read.index) {
        return false;
      }
    }
  }
  return true;
}

// flow.js `an`: the call that reads `binding` after `start`, with the smallest position.
JN* find_reader_call(const Binding* binding, const BlockPos& start,
                     const std::map<JN*, JN*>& parents) {
  JN* best = nullptr;
  long best_index = -1;
  for (JN* read : binding->reads) {
    const NodeParent up = strip_parens_up(read, parents);
    if (!up.parent || up.parent->kind != JK::Call ||
        js::unparen(up.parent->a.get()) != up.node) {
      continue;
    }
    const auto position = statement_position(read, parents);
    if (!position) continue;
    if (!ordered_between(start, *position, binding, parents)) continue;
    if (!best || position->index < best_index) {
      best = up.parent;
      best_index = position->index;
    }
  }
  return best;
}

// flow.js `ao`: move targets with exactly one write, capped at 16.
std::vector<const Binding*> single_write_aliases(const Binding* start, Collect& state) {
  std::vector<const Binding*> out;
  std::set<const Binding*> seen{start};
  std::vector<const Binding*> stack{start};
  while (!stack.empty() && out.size() < 16) {
    const Binding* current = stack.back();
    stack.pop_back();
    const auto moves = state.moves.find(current);
    if (moves == state.moves.end()) continue;
    for (const Binding* target : moves->second) {
      if (!target || !seen.insert(target).second) continue;
      const auto writes = state.writes.find(target);
      if (writes != state.writes.end() && writes->second.size() == 1) {
        out.push_back(target);
        stack.push_back(target);
      }
    }
  }
  return out;
}

// flow.js `ap`: the single write's statement position.
std::optional<BlockPos> single_write_position(const Binding* binding, Collect& state,
                                              const std::map<JN*, JN*>& parents) {
  const auto writes = state.writes.find(binding);
  if (writes == state.writes.end() || writes->second.size() != 1 || !writes->second[0]) {
    return std::nullopt;
  }
  return statement_position(writes->second[0], parents);
}

// flow.js `aq`: the call that invokes the wrapper (directly, through its binding, or aliases).
JN* find_wrapper_call(JN* wrapper, const std::map<JN*, JN*>& parents, Collect& state) {
  const NodeParent up = strip_parens_up(wrapper, parents);
  if (up.parent && up.parent->kind == JK::Call &&
      js::unparen(up.parent->a.get()) == wrapper) {
    return up.parent;
  }
  const Binding* name = bound_name(wrapper, parents);
  if (!name) return nullptr;
  const auto position = statement_position(wrapper, parents);
  if (!position) return nullptr;
  if (JN* call = find_reader_call(name, *position, parents)) return call;
  for (const Binding* alias : single_write_aliases(name, state)) {
    const auto alias_position = single_write_position(alias, state, parents);
    if (!alias_position) continue;
    if (JN* call = find_reader_call(alias, *alias_position, parents)) return call;
  }
  return nullptr;
}

// ---- flow.js ar/as: environment argument ------------------------------------------------------

// flow.js `ar`: how often each binding is the base of an Index.
std::vector<std::pair<const Binding*, long>> index_counts(JN* root) {
  std::vector<std::pair<const Binding*, long>> order;
  std::map<const Binding*, long> counts;
  walk_parents(*root, [&](JN* node, JN*) {
    if (node->kind != JK::Index) return;
    const Binding* base = de(node->a.get());
    if (!base) return;
    auto found = counts.find(base);
    if (found == counts.end()) {
      counts[base] = 1;
      order.push_back({base, 1});
    } else {
      found->second += 1;
      for (auto& entry : order) {
        if (entry.first == base) entry.second = found->second;
      }
    }
  });
  return order;
}

// flow.js `as`: the most-indexed binding that is neither a container part nor excluded.
const Binding* env_candidate(const VmDesc& desc, const std::set<const Binding*>& excluded,
                             const std::map<JN*, JN*>& parents) {
  std::set<const Binding*> taken{desc.spill, desc.pos, desc.args, desc.upvals, desc.qn};
  for (const Binding* register_binding : desc.registers) taken.insert(register_binding);
  for (const Binding* param : desc.fn->bindings) taken.insert(param);
  const Binding* best = nullptr;
  long best_count = 0;
  for (const auto& entry : index_counts(desc.fn)) {
    if (taken.count(entry.first) || excluded.count(entry.first)) continue;
    if (entry.second > best_count) {
      best = entry.first;
      best_count = entry.second;
    }
  }
  (void)parents;
  return best;
}

// ---- flow.js at: validate one container into an instance --------------------------------------

struct ValidateResult {
  std::unique_ptr<Instance> vm;
  std::string reason;
};

ValidateResult validate(const VmDesc& desc, const std::map<JN*, JN*>& parents,
                        std::shared_ptr<Collect> state) {
  Collect& collect = *state;
  JN* wrapper = enclosing_function(desc.fn, parents);
  if (!wrapper) return {nullptr, "container is not wrapped"};
  JN* call = find_wrapper_call(wrapper, parents, collect);
  if (!call) return {nullptr, "wrapper is not invoked"};
  const Binding* container_name = bound_name(desc.fn, parents);
  if (!container_name) return {nullptr, "container is not bound to a name"};

  auto instance = std::make_unique<Instance>();
  instance->wrapper = wrapper;
  instance->fe = call;
  instance->container = desc;
  instance->nr = container_name;

  // Roles: classify the wrapper call's arguments (first classification wins per role name).
  std::set<std::string> role_names;
  for (std::size_t i = 0; i < call->list.size(); ++i) {
    const std::string role = classify_through_writes(call->list[i].get(), collect);
    const Binding* param = i < wrapper->bindings.size() ? wrapper->bindings[i] : nullptr;
    if (role.empty() || !param || role_names.count(role)) continue;
    role_names.insert(role);
    instance->roles.push_back({role, follow_moves(param, collect)});
  }
  if (!role_names.count("unpack") && desc.Fn) {
    role_names.insert("unpack");
    instance->roles.push_back({"unpack", desc.Fn});
  }

  // Creators and the allocation analysis of the wrapper's inner functions.
  const std::vector<JN*> inners = inner_functions(wrapper, desc.fn);
  std::vector<JN*> non_creators;
  const Binding* env_binding = nullptr;
  std::unique_ptr<Instance::Upvalues> upvalues;
  for (JN* fn : inners) {
    const CreatorInfo creator = build_creator(fn, container_name, collect);
    if (creator.fn) {
      const Binding* name = bound_name(fn, parents);
      if (name) instance->creators[name] = creator;
      if (creator._e) env_binding = creator._e;  // last one wins, like the reference
      continue;
    }
    non_creators.push_back(fn);
    if (upvalues) continue;
    const auto counter = build_counter(fn);
    if (!counter) continue;
    upvalues = std::make_unique<Instance::Upvalues>();
    upvalues->alloc = bound_name(fn, parents);
    upvalues->counter = counter->counter;
    upvalues->refs = counter->refs;
    upvalues->table = find_refs_table(wrapper, counter->refs, collect);
  }
  if (instance->creators.empty()) return {nullptr, "no closure creator"};

  auto reaches_pred = [state](const Binding* source) {
    return [state, source](const JN* node) -> bool {
      if (!source) return false;
      const Binding* binding = de(node);
      if (!binding) return false;
      if (binding == source) return true;
      const std::set<const Binding*>* set = carriers_of(source, *state);
      return set && set->count(binding) > 0;
    };
  };
  if (upvalues) {
    upvalues->Xt = reaches_pred(upvalues->alloc);
    upvalues->Zt = reaches_pred(upvalues->table);
    upvalues->Mn = reaches_pred(upvalues->refs);
    upvalues->helpers = helper_names(non_creators, upvalues->Mn, parents);
    const std::vector<const Binding*> helpers = upvalues->helpers;
    upvalues->Jt = [state, helpers](const JN* node) -> bool {
      const Binding* binding = de(node);
      if (!binding) return false;
      for (const Binding* helper : helpers) {
        if (reaches(binding, helper, *state)) return true;
      }
      return false;
    };
    instance->upvalues = std::move(upvalues);
  }
  instance->container.Qt = reaches_pred(desc.upvals);

  // T: Call base -> creator (directly, then through move aliases; first creator wins).
  const std::map<const Binding*, CreatorInfo> creators = instance->creators;
  instance->resolve_creator = [creators, state](const JN* base) -> const CreatorInfo* {
    const Binding* binding = de(base);
    if (!binding) return nullptr;
    auto found = creators.find(binding);
    if (found != creators.end()) return &found->second;
    for (const auto& entry : creators) {
      if (reaches(binding, entry.first, *state)) return &entry.second;
    }
    return nullptr;
  };

  // Environment fallback.
  if (!role_names.count("env")) {
    std::set<const Binding*> excluded;
    for (const auto& role : instance->roles) excluded.insert(role.second);
    for (const auto& creator : instance->creators) excluded.insert(creator.first);
    if (env_binding) excluded.insert(env_binding);
    if (instance->upvalues) {
      excluded.insert(instance->upvalues->alloc);
      excluded.insert(instance->upvalues->counter);
      excluded.insert(instance->upvalues->refs);
      excluded.insert(instance->upvalues->table);
    }
    const Binding* env = env_candidate(desc, excluded, parents);
    if (!env) return {nullptr, "no environment argument"};
    role_names.insert("env");
    instance->roles.push_back({"env", env});
    instance->env = env;
  }

  // Entry closure: an outer call whose base is an inner call with a numeric id.
  const std::set<JN*> container_nodes = subtree_nodes(desc.fn);
  Instance::Entry entry;
  bool found_entry = false;
  walk_parents(*wrapper, [&](JN* node, JN*) -> bool {
    if (found_entry || container_nodes.count(node)) return false;
    if (node->kind != JK::Call) return true;
    const JN* inner = js::unparen(node->a.get());
    if (!inner || inner->kind != JK::Call) return true;
    const CreatorInfo* creator = instance->resolve_creator(inner->a.get());
    if (!creator) return true;
    const JN* id = inner->list.empty() ? nullptr : js::unparen(inner->list[0].get());
    if (!id || id->kind != JK::Number) return true;
    entry.O = id->num;
    entry.gi = de(inner->a.get());
    entry.vararg = creator->vararg;
    entry.arity = creator->arity;
    entry.er = inner->list.size() > 1 ? inner->list[1].get() : nullptr;
    entry.call = node;
    found_entry = true;
    return false;
  });
  if (!found_entry) return {nullptr, "no entry closure"};
  instance->entry = entry;
  return {std::move(instance), std::string()};
}

// ---- flow.js au: detect -----------------------------------------------------------------------

Result detect_impl(JN& chunk) {
  Result out;
  out.state = std::make_shared<Collect>();
  std::vector<JN*> functions;
  Collect& state = *out.state;
  walk_parents(chunk, [&](JN* node, JN* parent) {
    if (parent) out.parents[node] = parent;
    switch (node->kind) {
      case JK::Function:
        functions.push_back(node);
        break;
      case JK::Assignment: {
        const bool same = node->list.size() == node->list2.size();
        for (std::size_t i = 0; i < node->list.size(); ++i) {
          const Binding* target = de(node->list[i].get());
          JN* value = same ? node->list2[i].get() : nullptr;
          if (!target) continue;
          state.writes[target].push_back(value);
          const Binding* source = value ? de(value) : nullptr;
          if (source) state.moves[source].push_back(target);
        }
        return;
      }
      case JK::LocalDeclaration: {
        if (node->list.empty()) return;
        const bool same = node->names.size() == node->list.size();
        for (std::size_t i = 0; i < node->bindings.size(); ++i) {
          const Binding* target = node->bindings[i];
          JN* value = same ? node->list[i].get() : nullptr;
          if (!target) continue;
          state.writes[target].push_back(value);
          const Binding* source = value ? de(value) : nullptr;
          if (source) state.moves[source].push_back(target);
        }
        return;
      }
      case JK::LocalFunction: {
        const Binding* target = node->binding;
        JN* value = node->a.get();
        if (!target) return;
        state.writes[target].push_back(value);
        const Binding* source = value ? de(value) : nullptr;
        if (source) state.moves[source].push_back(target);
        return;
      }
      case JK::NumericFor: {
        const Binding* target = node->binding;
        if (!target) return;
        state.writes[target].push_back(nullptr);
        return;
      }
      case JK::GenericFor:
        for (const Binding* target : node->bindings) {
          if (!target) continue;
          state.writes[target].push_back(nullptr);
        }
        return;
      default:
        return;
    }
  });
  for (JN* fn : functions) {
    VmDesc desc = build_container(fn, state);
    if (!desc.fn) continue;
    ValidateResult result = validate(desc, out.parents, out.state);
    if (result.vm) out.instances.push_back(std::move(result.vm));
    else out.rejected.push_back({fn, result.reason});
  }
  return out;
}

}  // namespace

Collect collect(JN& chunk, std::map<JN*, JN*>& parents, std::vector<JN*>& functions) {
  return collect_impl(chunk, parents, functions);
}

std::map<JN*, JN*> parent_map(JN& chunk) {
  std::map<JN*, JN*> out;
  walk_parents(chunk, [&](JN* node, JN* parent) {
    if (parent) out[node] = parent;
  });
  return out;
}

const Binding* de(const JN* node) {
  const JN* plain = js::unparen(node);
  return plain && plain->kind == JK::Name ? plain->binding : nullptr;
}

bool carries_value(const JN* node, const Binding* source, Collect& state) {
  return reaches(de(node), source, state);
}

Result detect(JN& chunk) { return detect_impl(chunk); }

}  // namespace detect
}  // namespace prometheus
