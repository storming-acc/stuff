#include "proxy.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "evaluator.hpp"
#include "runtime.hpp"

namespace prometheus {
namespace proxy {
namespace {

// The probe sentinels of flow.js (x and z). They contain a NUL, so they are built with explicit
// lengths; a C string literal would stop at the NUL.
const std::string kHeld("\0proxy-held", 11);
const std::string kGiven("\0proxy-given", 12);

}  // namespace

std::optional<std::string> classify_accessor(const js::JN& function, const std::string& key) {
  if (function.kind != js::JK::Function || function.names.size() != 2) return std::nullopt;
  evaluator::Options options;
  options.step_limit = 20000;
  options.call_depth = 16;
  options.lenient = true;
  evaluator::Machine machine(options);
  runtime::Table* table = machine.new_table();
  table->set(runtime::Value(key), runtime::Value(kHeld));
  std::vector<runtime::Value> results;
  try {
    const runtime::Value fn = machine.closure(function);
    results = machine.call(fn, {runtime::Value(table), runtime::Value(kGiven)});
  } catch (...) {
    return std::nullopt;
  }
  const runtime::Value held = table->get(runtime::Value(key));
  const bool first_nil = results.empty() || std::holds_alternative<std::monostate>(results[0]);
  if (held == runtime::Value(kGiven) && first_nil && results.size() <= 1) return std::string("set");
  if (held == runtime::Value(kHeld) && results.size() == 1 && results[0] == runtime::Value(kHeld)) {
    return std::string("get");
  }
  return std::nullopt;
}

bool pure_thunk(const js::JN& function) {
  if (function.kind != js::JK::Function || !function.names.empty()) return false;
  evaluator::Options options;
  options.step_limit = 20000;
  options.call_depth = 16;
  evaluator::Machine machine(options);
  try {
    const runtime::Value fn = machine.closure(function);
    std::vector<runtime::Value> results;
    const runtime::Frame frame = runtime::record([&] { results = machine.call(fn, {}); });
    return results.empty() && frame.writes.empty();
  } catch (...) {
    return false;
  }
}

}  // namespace proxy
}  // namespace prometheus

// ---- binding layer -----------------------------------------------------------------------------

namespace prometheus {
namespace proxy {
namespace {

using js::Binding;
using js::JK;
using js::JN;
using js::NP;

std::string to_utf8(const js::S& text) {
  std::string out;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char16_t unit = text[i];
    std::uint32_t code = unit;
    if (unit >= 0xD800 && unit <= 0xDBFF && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
      code = 0x10000 + ((static_cast<std::uint32_t>(unit) - 0xD800) << 10) + (text[i + 1] - 0xDC00);
      i += 1;
    }
    if (code < 0x80) {
      out += static_cast<char>(code);
    } else if (code < 0x800) {
      out += static_cast<char>(0xC0 | (code >> 6));
      out += static_cast<char>(0x80 | (code & 0x3F));
    } else if (code < 0x10000) {
      out += static_cast<char>(0xE0 | (code >> 12));
      out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (code & 0x3F));
    } else {
      out += static_cast<char>(0xF0 | (code >> 18));
      out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
      out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (code & 0x3F));
    }
  }
  return out;
}

// flow.js unparen: strips Paren nodes.
const JN* unparen(const JN* node) {
  while (node && node->kind == JK::Paren) node = node->a.get();
  return node;
}

// flow.js u(entry): the key of a keyed table entry when the key is a string literal.
const js::S* string_key(const JN& entry) {
  if (entry.kind != JK::Entry || !entry.ekey) return nullptr;
  const JN* key = unparen(entry.a.get());
  if (!key || key->kind != JK::String) return nullptr;
  return &key->str;
}

// flow.js t: the arithmetic metamethods a proxy metatable may carry besides __index.
bool arithmetic_metamethod(const js::S& name) {
  static const char* const names[] = {"__add", "__sub", "__mul", "__div", "__pow", "__concat"};
  for (const char* candidate : names) {
    if (name == js::S(candidate, candidate + std::char_traits<char>::length(candidate))) return true;
  }
  return false;
}

}  // namespace

Definitions definitions(JN& root) {
  Definitions out;
  std::vector<const Binding*> sequence;
  std::set<const Binding*> bad;
  // flow.js W's f(binding, value, index, assignment).
  auto define = [&](const Binding* binding, NP* slot, const JN* value, bool assignment) {
    if (!binding || binding->kind == Binding::Kind::Global || bad.count(binding)) return;
    if (out.value.count(binding) || binding->writes.size() != (assignment ? 1u : 0u)) {
      bad.insert(binding);
      out.value.erase(binding);
      out.slot.erase(binding);
      return;
    }
    out.value[binding] = value;
    if (slot) out.slot[binding] = slot;
    sequence.push_back(binding);
  };
  std::function<void(JN&)> visit = [&](JN& node) {
    switch (node.kind) {
      case JK::LocalDeclaration:
        if (node.bindings.size() == node.list.size()) {
          for (std::size_t i = 0; i < node.bindings.size(); ++i) define(node.bindings[i], &node.list[i], node.list[i].get(), false);
        }
        break;
      case JK::LocalFunction:
        if (node.binding) define(node.binding, nullptr, node.a.get(), false);
        break;
      case JK::Assignment:
        if (node.list.size() == node.list2.size()) {
          for (std::size_t i = 0; i < node.list.size(); ++i) {
            const JN* target = unparen(node.list[i].get());
            if (target && target->kind == JK::Name) define(target->binding, &node.list2[i], node.list2[i].get(), true);
          }
        }
        break;
      default:
        break;
    }
    js::for_each_child(node, [&](NP& child) {
      if (child) visit(*child);
    });
  };
  visit(root);
  for (const Binding* binding : sequence) {
    if (out.value.count(binding)) out.order.push_back(binding);
  }
  return out;
}

const JN* definition(const Definitions& defs, const Binding* binding) {
  if (!binding) return nullptr;
  const auto slot = defs.slot.find(binding);
  if (slot != defs.slot.end()) return slot->second->get();  // the current expression (rewrites update it)
  const auto found = defs.value.find(binding);
  return found == defs.value.end() ? nullptr : found->second;
}

std::set<const Binding*> setmetatable_aliases(const Definitions& defs) {
  std::set<const Binding*> out;
  for (const Binding* binding : defs.order) {
    const JN* value = unparen(definition(defs, binding));
    if (js::is_global_name(value) && value->str == js::S(u"setmetatable")) out.insert(binding);
  }
  bool changed = true;
  while (changed) {
    changed = false;
    for (const Binding* binding : defs.order) {
      if (out.count(binding)) continue;
      const JN* value = unparen(definition(defs, binding));
      if (value && value->kind == JK::Name && value->binding && out.count(value->binding)) {
        out.insert(binding);
        changed = true;
      }
    }
  }
  return out;
}

std::optional<ProxyTable> proxy_call(const JN& node, const std::set<const Binding*>& aliases, const Definitions& defs) {
  const JN* call = unparen(&node);
  if (!call || call->kind != JK::Call) return std::nullopt;
  const JN* callee = unparen(call->a.get());
  if (call->list.size() != 2) return std::nullopt;
  const bool through_alias = callee && callee->kind == JK::Name && callee->binding && aliases.count(callee->binding);
  const bool direct = js::is_global_name(callee) && callee->str == js::S(u"setmetatable");
  if (!through_alias && !direct) return std::nullopt;
  const JN* table = unparen(call->list[0].get());
  const JN* meta = unparen(call->list[1].get());
  if (!table || table->kind != JK::Table || !meta || meta->kind != JK::Table) return std::nullopt;
  if (table->list.size() != 1 || meta->list.size() != 2) return std::nullopt;
  const js::S* field = string_key(*table->list[0]);
  if (!field) return std::nullopt;
  const std::string field_text = to_utf8(*field);
  std::map<std::string, std::string> roles;  // "set" / "get" -> metatable key
  for (const NP& entry : meta->list) {
    const js::S* key = string_key(*entry);
    if (!key || (*key != js::S(u"__index") && !arithmetic_metamethod(*key))) return std::nullopt;
    const std::optional<std::string> role = classify_bound(*entry->b, field_text, defs);
    if (!role || roles.count(*role)) return std::nullopt;
    roles[*role] = to_utf8(*key);
  }
  if (!roles.count("set") || !roles.count("get")) return std::nullopt;
  ProxyTable out;
  out.field = field_text;
  out.field16 = *field;
  out.set_key = roles["set"];
  out.get_key = roles["get"];
  out.init = table->list[0]->b.get();
  out.entry = table->list[0].get();
  return out;
}

std::optional<std::string> classify_bound(const JN& node, const std::string& key, const Definitions& defs) {
  // flow.js w(a, c): follows single-assignment Name bindings to a Function, at most 8 steps.
  const JN* current = unparen(&node);
  std::set<const Binding*> seen;
  for (int step = 0; current && step < 8; ++step) {
    if (current->kind == JK::Function) return classify_accessor(*current, key);
    if (current->kind != JK::Name || !current->binding || seen.count(current->binding)) return std::nullopt;
    seen.insert(current->binding);
    current = unparen(definition(defs, current->binding));
  }
  return std::nullopt;
}

}  // namespace proxy
}  // namespace prometheus

// ---- 06-proxy pass (flow.js `at`) --------------------------------------------------------------

namespace prometheus {
namespace proxy {
namespace {

// A proxy record (flow.js proxy objects). Declared proxies come from `ah` and carry the binding's
// name; inline proxies (flow.js `aj`, a setmetatable call used directly) do not.
struct Record {
  const Binding* binding = nullptr;
  std::optional<js::S> name;
  js::S field;
  JN* node = nullptr;   // declared: the table constructor's value (flow.js init)
  NP* slot = nullptr;   // inline: the table entry's value slot (flow.js at.value), kept live by rewrites
};

// flow.js ak result: the proxy and the binding it was reached through (null for inline calls).
struct Access {
  Record* proxy = nullptr;
  const Binding* via = nullptr;
};

NP make_name(const js::S& name) {
  NP node = std::make_unique<JN>(JK::Name);
  node->str = name;
  return node;
}

// Deep copy that keeps the resolved bindings (flow.js clone via `ax`).
NP clone_node(const JN& node) {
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
  if (node.a) out->a = clone_node(*node.a);
  if (node.b) out->b = clone_node(*node.b);
  if (node.c) out->c = clone_node(*node.c);
  if (node.d) out->d = clone_node(*node.d);
  if (node.els) out->els = clone_node(*node.els);
  for (const NP& child : node.list) out->list.push_back(child ? clone_node(*child) : nullptr);
  for (const NP& child : node.list2) out->list2.push_back(child ? clone_node(*child) : nullptr);
  for (const auto& [condition, block] : node.elifs) {
    out->elifs.emplace_back(condition ? clone_node(*condition) : nullptr, block ? clone_node(*block) : nullptr);
  }
  return out;
}

class Pass {
 public:
  Pass(JN& chunk, PassReport& report) : chunk_(chunk), report_(report) {}

  void run(const std::function<void()>& resolve) {
    resolve();  // a.resolve()
    defs_ = definitions(chunk_);
    aliases_ = setmetatable_aliases(defs_);
    if (aliases_.empty()) return;
    declare_proxies();      // ah
    propagate_aliases();    // ai
    find_inline();          // aj
    if (proxies_.empty() && inline_.empty()) return;
    find_written();         // an
    rewrite_targets(chunk_);  // as, for every Block statement
    rewrite_reads(chunk_);    // the am/aq transform over the chunk
    resolve();
    const long unproxied = report_.locals + report_.reads + report_.assignments + report_.targets;
    if (unproxied) {
      report_.notes.emplace_back("unproxied " + std::to_string(report_.locals) + " local(s): " +
                                     std::to_string(report_.reads) + " read(s), " +
                                     std::to_string(report_.assignments) + " assignment(s)",
                                 unproxied);
    }
    const std::pair<const char*, long> counters[] = {
        {"locals", report_.locals},
        {"reads", report_.reads},
        {"assignments", report_.assignments},
        {"targets", report_.targets},
    };
    for (const auto& [name, count] : counters) {
      if (count) report_.bumps.emplace_back(std::string("unproxy.") + name, count);
    }
  }

 private:
  // flow.js ah: single-assignment bindings whose value is a proxy table constructor. The call is
  // replaced by the constructor's value, which the record keeps.
  void declare_proxies() {
    for (const Binding* binding : defs_.order) {
      const auto slot = defs_.slot.find(binding);
      if (slot == defs_.slot.end()) continue;  // local functions cannot be proxy calls
      const JN* current = definition(defs_, binding);
      if (!current) continue;
      const auto found = proxy_call(*current, aliases_, defs_);
      if (!found) continue;
      JN* entry = const_cast<JN*>(found->entry);
      JN* value = entry->b.get();
      NP owned = std::move(entry->b);  // the value now lives in the declaration slot
      retired_.push_back(std::move(*slot->second));  // the call (or parenthesised call), kept alive
      *slot->second = std::move(owned);
      auto record = std::make_unique<Record>();
      record->binding = binding;
      record->name = binding->name;
      record->field = found->field16;
      record->node = value;
      proxies_[binding] = record.get();
      records_.push_back(std::move(record));
      report_.locals += 1;
    }
  }

  // flow.js ai: bindings that copy a proxy binding share its record.
  void propagate_aliases() {
    bool changed = true;
    while (changed) {
      changed = false;
      for (const Binding* binding : defs_.order) {
        if (proxies_.count(binding)) continue;
        const JN* value = unparen(definition(defs_, binding));
        if (!value || value->kind != JK::Name || !value->binding) continue;
        const auto found = proxies_.find(value->binding);
        if (found == proxies_.end()) continue;
        proxies_[binding] = found->second;
        changed = true;
      }
    }
  }

  // flow.js aj: setmetatable calls used directly, as an expression.
  void find_inline() {
    std::function<void(JN&)> visit = [&](JN& node) {
      if (node.kind == JK::Call) {
        const auto found = proxy_call(node, aliases_, defs_);
        if (found) {
          JN* entry = const_cast<JN*>(found->entry);
          auto record = std::make_unique<Record>();
          record->field = found->field16;
          record->slot = &entry->b;
          inline_[&node] = record.get();
          records_.push_back(std::move(record));
          report_.locals += 1;
        }
      }
      js::for_each_child(node, [&](NP& child) {
        if (child) visit(*child);
      });
    };
    visit(chunk_);
  }

  // flow.js an: proxies whose field is written through an assignment target.
  void find_written() {
    std::function<void(JN&)> visit = [&](JN& node) {
      if (node.kind == JK::Assignment) {
        for (const NP& target : node.list) {
          const JN* t = unparen(target.get());
          if (!t || t->kind != JK::Index) continue;
          const auto access_result = access(t->a.get());
          if (access_result) written_.insert(access_result->proxy);
        }
      }
      js::for_each_child(node, [&](NP& child) {
        if (child) visit(*child);
      });
    };
    visit(chunk_);
  }

  // flow.js ak: the proxy an expression denotes (an inline call, or a name bound to a proxy).
  std::optional<Access> access(const JN* node) const {
    const JN* c = unparen(node);
    if (!c) return std::nullopt;
    const auto inline_found = inline_.find(c);
    if (inline_found != inline_.end()) return Access{inline_found->second, nullptr};
    if (c->kind != JK::Name || !c->binding) return std::nullopt;
    const auto found = proxies_.find(c->binding);
    if (found == proxies_.end()) return std::nullopt;
    return Access{found->second, c->binding};
  }

  // flow.js am: an Index of a proxy by its own field name.
  std::optional<Access> field_read(const JN& node) const {
    if (node.kind != JK::Index) return std::nullopt;
    const auto acc = access(node.a.get());
    if (!acc) return std::nullopt;
    const JN* key = unparen(node.b.get());
    if (!key || key->kind != JK::String || key->str != acc->proxy->field) return std::nullopt;
    return acc;
  }

  // flow.js ao: the name a proxy access is written with (its binding name, or the proxy's own).
  std::optional<js::S> access_name(const Access& acc) const {
    std::optional<js::S> name;
    if (acc.via && !written_.count(acc.proxy)) {
      name = acc.via->name;
    } else {
      name = acc.proxy->name;
    }
    if (!name || name->empty()) return std::nullopt;
    return name;
  }

  // flow.js ap: the proxy's constructor value (the entry's current value for inline proxies).
  static const JN* proxy_value(const Record& record) {
    return record.slot ? (*record.slot).get() : record.node;
  }

  // flow.js as: an assignment to a proxy field becomes an assignment to the proxy's name.
  void rewrite_targets(JN& node) {
    if (node.kind == JK::Assignment) {
      for (NP& target : node.list) {
        const JN* t = unparen(target.get());
        if (!t || t->kind != JK::Index) continue;
        const auto acc = access(t->a.get());
        if (!acc) continue;
        const auto name = access_name(*acc);
        if (!name) continue;
        const JN* key = unparen(t->b.get());
        if (!key || key->kind != JK::String || key->str != acc->proxy->field) continue;
        report_.targets += 1;
        NP replacement = make_name(*name);
        retired_.push_back(std::move(target));
        target = std::move(replacement);
      }
    }
    js::for_each_child(node, [&](NP& child) {
      if (child) rewrite_targets(*child);
    });
  }

  // flow.js transform in `at`: post-order replacement of proxy field reads (aq).
  void rewrite_reads(NP& slot) {
    js::for_each_child(*slot, [&](NP& child) {
      if (child) rewrite_reads(child);
    });
    const auto acc = field_read(*slot);
    if (!acc) return;
    report_.reads += 1;
    const auto name = access_name(*acc);
    NP replacement = name ? make_name(*name) : clone_node(*proxy_value(*acc->proxy));
    retired_.push_back(std::move(slot));
    slot = std::move(replacement);
  }

  void rewrite_reads(JN& node) {
    // The chunk root itself is never an Index, so the slot form is only needed below it.
    js::for_each_child(node, [&](NP& child) {
      if (child) rewrite_reads(child);
    });
  }

  JN& chunk_;
  PassReport& report_;
  Definitions defs_;
  std::set<const Binding*> aliases_;
  std::deque<std::unique_ptr<Record>> records_;
  std::map<const Binding*, Record*> proxies_;
  std::map<const JN*, Record*> inline_;
  std::set<const Record*> written_;
  std::vector<NP> retired_;
};

}  // namespace

PassReport run_pass(js::JN& chunk, const std::function<void()>& resolve) {
  PassReport report;
  Pass pass(chunk, report);
  pass.run(resolve);
  return report;
}

}  // namespace proxy
}  // namespace prometheus
