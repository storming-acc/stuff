#include "copies.hpp"

#include "positions.hpp"
#include "predicates.hpp"
#include "scope.hpp"
#include "visibility.hpp"

#include <map>
#include <memory>
#include <set>
#include <unordered_map>
#include <vector>

namespace prometheus {
namespace js {
namespace {


// Pre-order walk over the node tree, children in traversal order (src/traversal.js walk).
template <class F>
void preorder(JN& node, F&& visit) {
  visit(node);
  for_each_child(node, [&](NP& child) { preorder(*child, visit); });
}

using Parents = std::unordered_map<const JN*, const JN*>;  // src/flow.js at.Gs (parent map)

Parents parents_of(JN& root) {
  Parents out;
  preorder(root, [&](JN& node) {
    for_each_child(node, [&](NP& child) { out[child.get()] = &node; });
  });
  return out;
}

const JN* parent_of(const Parents& parents, const JN* node) {
  const auto found = parents.find(node);
  return found == parents.end() ? nullptr : found->second;
}

// src/flow.js at.Mi: the statement of `block` that contains `node` (the node directly below
// its enclosing Block), or null.
const JN* statement_of(const Parents& parents, const JN* node) {
  const JN* at = node;
  const JN* up = parent_of(parents, at);
  while (up && up->kind != JK::Block) {
    at = up;
    up = parent_of(parents, at);
  }
  return up ? at : nullptr;
}

// src/flow.js at.Ks/at.w: the binding a statement assigns the function node `function_node` to.
Binding* function_binding(const JN* statement, const JN* function_node) {
  if (!statement) return nullptr;
  if (statement->kind == JK::LocalFunction) {
    return statement->a.get() == function_node ? statement->binding : nullptr;
  }
  const std::vector<NP>* expressions = nullptr;
  if (statement->kind == JK::LocalDeclaration) expressions = &statement->list;
  if (statement->kind == JK::Assignment) expressions = &statement->list2;
  if (!expressions || expressions->size() != 1) return nullptr;
  if (bare((*expressions)[0].get()) != function_node) return nullptr;
  if (statement->kind == JK::LocalDeclaration) {
    return statement->names.size() == 1 && !statement->bindings.empty() ? statement->bindings[0] : nullptr;
  }
  if (statement->list.size() != 1) return nullptr;
  const JN* target = bare(statement->list[0].get());
  return target && target->kind == JK::Name ? target->binding : nullptr;
}

// src/flow.js at.z: the bare Name expressions of a statement that refer to `binding`.
std::set<const JN*> names_in_expressions(const JN* statement, const Binding* binding) {
  std::set<const JN*> out;
  const std::vector<NP>* expressions = nullptr;
  if (statement && statement->kind == JK::LocalDeclaration) expressions = &statement->list;
  if (statement && statement->kind == JK::Assignment) expressions = &statement->list2;
  if (!expressions) return out;
  for (const auto& expression : *expressions) {
    const JN* name = bare(expression.get());
    if (name && name->kind == JK::Name && name->binding == binding) out.insert(name);
  }
  return out;
}

// Every node of the subtree of `root` that is a Name referring to `binding` (src/flow.js collect).
std::vector<const JN*> name_refs(JN& root, const Binding* binding) {
  std::vector<const JN*> out;
  preorder(root, [&](JN& node) {
    if (node.kind == JK::Name && node.binding == binding) out.push_back(&node);
  });
  return out;
}

struct Event {
  int valued = 0;
  int opaque = 0;
  int empty = 0;
  JN* value = nullptr;
  const JN* at = nullptr;
};

// src/flow.js at.s: how each local is written across the chunk, in first-touch order.
struct Events {
  std::vector<Binding*> order;
  std::map<Binding*, Event> table;

  Event& touch(Binding* binding) {
    auto found = table.find(binding);
    if (found == table.end()) {
      order.push_back(binding);
      found = table.emplace(binding, Event{}).first;
    }
    return found->second;
  }
  const Event* find(Binding* binding) const {
    const auto found = table.find(binding);
    return found == table.end() ? nullptr : &found->second;
  }
};

Events collect_events(JN& root) {
  Events out;
  preorder(root, [&](JN& node) {
    if (node.kind == JK::LocalDeclaration) {
      const bool same = node.list.size() == node.names.size();
      for (std::size_t f = 0; f < node.bindings.size(); ++f) {
        Binding* binding = node.bindings[f];
        if (!is_local(binding)) continue;
        Event& event = out.touch(binding);
        if (node.list.empty()) {
          event.empty += 1;
        } else if (same) {
          event.valued += 1;
          event.value = node.list[f].get();
          event.at = &node;
        } else {
          event.opaque += 1;
        }
      }
    } else if (node.kind == JK::Assignment) {
      const bool same = node.list.size() == node.list2.size();
      for (std::size_t g = 0; g < node.list.size(); ++g) {
        const JN* target = bare(node.list[g].get());
        if (!target || target->kind != JK::Name || !is_local(target->binding)) continue;
        Event& event = out.touch(target->binding);
        if (same) {
          event.valued += 1;
          event.value = node.list2[g].get();
          event.at = &node;
        } else {
          event.opaque += 1;
        }
      }
    } else if (node.kind == JK::LocalFunction) {
      Event& event = out.touch(node.binding);
      event.valued += 1;
      event.value = nullptr;
      event.at = &node;
    } else if (node.kind == JK::FunctionDeclaration) {
      const JN* target = bare(node.a.get());
      if (target && target->kind == JK::Name && is_local(target->binding)) {
        Event& event = out.touch(target->binding);
        event.valued += 1;
        event.value = nullptr;
        event.at = &node;
      }
    } else if (node.kind == JK::GenericFor || node.kind == JK::Function) {
      // Numeric loop variables have a single `binding` and no `bindings` list in the reference,
      // so they are not counted here.
      for (Binding* binding : node.bindings) {
        if (is_local(binding)) out.touch(binding).opaque += 1;
      }
    }
  });
  return out;
}

// src/flow.js at.aa: the binding's declaration and its single value can be carried to `use`
// with no write in between (the sealed check).
bool sealed(const Positions& positions, const Binding* binding, const JN* declaration, const JN* use) {
  if (!is_local(binding) || binding->declaration != declaration) return false;
  const Frame* f = positions.path(declaration);
  const Frame* g = positions.path(use);
  if (!f || !g || f->depth != g->depth || f->up != g->up) return false;
  const JN* block = f->block;
  if (block != g->block) return false;
  const std::size_t j = f->at;
  const std::size_t k = g->at;
  if (j >= k) return false;
  const std::set<const JN*> allowed = names_in_expressions(use, binding);
  const auto& statements = block->list;
  for (std::size_t a = j + 1; a <= k; ++a) {
    const auto refs = name_refs(*statements[a], binding);
    if (a == k) {
      for (const JN* ref : refs) {
        if (!allowed.count(ref)) return false;
      }
    } else if (!refs.empty()) {
      return false;
    }
  }
  return true;
}

// src/flow.js at.ab: `read` sits inside a function declared in the same block as `use` whose
// value is sealed up to `use`.
bool reaches_function(const Parents& parents, const Positions& positions, const JN* read, const JN* use) {
  const Frame* f = positions.path(use);
  if (!f) return false;
  const JN* block = f->block;
  for (const JN* up = parent_of(parents, read); up; up = parent_of(parents, up)) {
    if (up->kind != JK::Function) continue;
    const JN* statement = statement_of(parents, up);
    const Frame* d = statement ? positions.path(statement) : nullptr;
    if (d && d->depth == f->depth && d->block == block) {
      const Binding* binding = function_binding(statement, up);
      return binding && sealed(positions, binding, statement, use);
    }
  }
  return false;
}

// src/flow.js at.ac: the event is a single value with no opaque writes, and every read is
// after it (or inside a function that is sealed).
bool single_value(const Positions& positions, const Binding* binding, const Event* event,
                  const Parents& parents) {
  if (!event || event->valued != 1 || event->opaque) return false;
  const auto& reads = binding->reads;
  if (reads.empty()) return false;
  if (event->empty == 0) return true;
  for (const JN* read : reads) {
    if (read == event->at || positions.precedes(event->at, read)) continue;
    if (reaches_function(parents, positions, read, event->at)) continue;
    return false;
  }
  return true;
}

// src/flow.js at.ad: the nearest enclosing Function of a node, or null.
const JN* enclosing_function(const Parents& parents, const JN* node) {
  for (const JN* up = parent_of(parents, node); up; up = parent_of(parents, up)) {
    if (up->kind == JK::Function) return up;
  }
  return nullptr;
}

// src/flow.js at.ae: the loops (While, Repeat, NumericFor, GenericFor) around a node, the node
// itself included.
std::set<const JN*> enclosing_loops(const Parents& parents, const JN* node) {
  std::set<const JN*> out;
  for (const JN* up = node; up; up = parent_of(parents, up)) {
    if (up->kind == JK::While || up->kind == JK::Repeat || up->kind == JK::NumericFor
        || up->kind == JK::GenericFor) {
      out.insert(up);
    }
  }
  return out;
}

// src/flow.js at.af: a write to the source binding can happen between its copy and `use`.
bool rewritten(const Parents& parents, const Positions& positions, const Binding* source, const JN* use) {
  const auto loops = enclosing_loops(parents, use);
  std::vector<const JN*> writes(source->writes.begin(), source->writes.end());
  const JN* declaration = source->declaration;
  if (declaration && (declaration->kind == JK::NumericFor || declaration->kind == JK::GenericFor)) {
    writes.push_back(declaration);
  }
  for (const JN* write : writes) {
    for (const JN* loop : enclosing_loops(parents, write)) {
      if (loops.count(loop)) return true;
    }
    if (write != use && !positions.precedes(write, use)) return true;
  }
  return false;
}

}  // namespace

std::size_t propagate_copies(JN& chunk) {
  const Positions positions(chunk);
  const Parents parents = parents_of(chunk);
  const Events events = collect_events(chunk);
  const auto counts = declaration_counts(chunk);

  // Copies that may be replaced by their source (src/flow.js `i`).
  std::map<Binding*, Binding*> copies;
  for (Binding* binding : events.order) {
    const Event& event = events.table.at(binding);
    if (!single_value(positions, binding, &event, parents)) continue;
    const JN* source_name = bare(event.value);
    if (!source_name || source_name->kind != JK::Name) continue;
    Binding* source = source_name->binding;
    if (!is_local(source) || source == binding || !unshadowed(counts, source->name)) continue;
    const Event* source_event = events.find(source);
    if (source_event && source_event->valued > 1) continue;
    if (source_event && source_event->opaque > 1) continue;
    if (source_event && source_event->valued == 1 && source_event->at != event.at
        && !positions.precedes(source_event->at, event.at)) {
      continue;
    }
    const auto& reads = binding->reads;
    bool all_visible = true;
    for (const JN* read : reads) {
      if (!sees_declaration(positions, source, read)) {
        all_visible = false;
        break;
      }
    }
    if (!all_visible) continue;
    bool crosses_function = false;
    for (const JN* read : reads) {
      if (enclosing_function(parents, read) != enclosing_function(parents, event.at)) {
        crosses_function = true;
        break;
      }
    }
    if (crosses_function && rewritten(parents, positions, source, event.at)) continue;
    copies[binding] = source;
  }
  if (copies.empty()) return 0;

  // The end of each chain of copies (src/flow.js `j`), bounded like the reference.
  auto final_source = [&](Binding* binding) {
    Binding* current = binding;
    for (int step = 0; step < 1000 && copies.count(current); ++step) current = copies[current];
    return current;
  };

  // Names that are assignment targets keep their binding (src/flow.js `o`).
  std::set<const JN*> assigned;
  preorder(chunk, [&](JN& node) {
    if (node.kind != JK::Assignment) return;
    for (const auto& target : node.list) {
      const JN* name = bare(target.get());
      if (name && name->kind == JK::Name) assigned.insert(name);
    }
  });

  // The replaced Name nodes are freed here, and Binding::reads still points at them: callers
  // must not read the binding lists after this pass (the driver detaches the bindings).
  std::size_t changed = 0;
  auto replace = [&](NP& slot) {
    JN* node = slot.get();
    if (node->kind != JK::Name || !node->binding || assigned.count(node) || !copies.count(node->binding)) return;
    Binding* source = final_source(node->binding);
    if (source == node->binding) return;
    changed += 1;
    auto name = std::make_unique<JN>(JK::Name);
    name->str = source->name;
    name->binding = source;
    slot = std::move(name);
  };
  for_each_child(chunk, [&](NP& child) { transform(child, replace); });
  return changed;
}

}  // namespace js
}  // namespace prometheus
