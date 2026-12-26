#include "name10.hpp"

#include "builders.hpp"
#include "engine.hpp"
#include "js_ast.hpp"
#include "passes.hpp"
#include "vars.hpp"

#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <vector>

namespace prometheus {
namespace name10 {
namespace {

using js::Binding;
using js::JN;
using js::JK;
using js::NP;
using js::S;

// ------------------------------------------------------------------ flow.js module c (word chars)
bool is_digit(char16_t c) { return c >= u'0' && c <= u'9'; }
bool is_lower(char16_t c) { return c >= u'a' && c <= u'z'; }
bool is_upper(char16_t c) { return c >= u'A' && c <= u'Z'; }

// flow.js j.c (`k`): a binding that is not global.
bool is_own(const Binding* binding) {
  return binding && binding->kind != Binding::Kind::Global;
}

// flow.js y.bare (`p`): strip Paren wrappers.
const JN* bare(const JN* node) { return js::unparen(node); }

bool plain(const S& name) { return js::plain_identifier_public(name); }

// ------------------------------------------------------------------ flow.js bc (suggest)
// q: split an identifier into camel-case segments ([A-Z]+ | [a-z0-9]+ runs).
std::vector<S> segments(const S& word) {
  std::vector<S> out;
  std::size_t at = 0;
  while (at < word.size()) {
    const char16_t head = word[at];
    if (!is_upper(head) && !is_lower(head) && !is_digit(head)) {
      at += 1;
      continue;
    }
    std::size_t end = at;
    if (is_upper(head)) {
      while (end < word.size() && is_upper(word[end])) end += 1;
      const std::size_t run = end - at;
      if (run >= 3 && end < word.size() && is_lower(word[end])) {
        end -= 1;
      } else if (run == 1) {
        while (end < word.size() && (is_lower(word[end]) || is_digit(word[end]))) end += 1;
      } else if (end < word.size() && is_lower(word[end])) {
        while (end < word.size() && (is_lower(word[end]) || is_digit(word[end]))) end += 1;
      }
    } else {
      while (end < word.size() && (is_lower(word[end]) || is_digit(word[end]))) end += 1;
    }
    out.push_back(word.substr(at, end - at));
    at = end;
  }
  return out;
}

// r: lower the first segment, title-case the rest (all-upper runs stay), then validate.
S camel(const S& text) {
  const std::vector<S> parts = segments(text);
  if (parts.empty()) return S();
  S lower_first = parts[0];
  for (char16_t& c : lower_first) {
    if (is_upper(c)) c = static_cast<char16_t>(c - u'A' + u'a');
  }
  S out = lower_first;
  for (std::size_t i = 1; i < parts.size(); ++i) {
    const S& part = parts[i];
    bool all_upper = part.size() > 1;
    for (char16_t c : part) {
      if (!is_upper(c)) all_upper = false;
    }
    if (all_upper) {
      out += part;
    } else {
      S title = part;
      if (!title.empty() && is_lower(title[0])) {
        title[0] = static_cast<char16_t>(title[0] - u'a' + u'A');
      }
      out += title;
    }
  }
  return plain(out) ? out : S();
}

// r (the exported spelling): camelCase of the segments, validated.
std::optional<S> spell(const S& text) {
  const S out = camel(text);
  if (out.empty()) return std::nullopt;
  return out;
}

// s: strip trailing digits.
S strip_digits(const S& name) {
  std::size_t end = name.size();
  while (end > 1 && is_digit(name[end - 1])) end -= 1;
  return name.substr(0, end);
}

// t: the spelled word of a string literal expression.
std::optional<S> spelled_of(const JN* expr) {
  const JN* node = bare(expr);
  if (!node || node->kind != JK::String) return std::nullopt;
  return spell(node->str);
}

// u: `base.<String key>` → the key text.
std::optional<S> index_key(const JN* node) {
  const JN* flat = bare(node);
  if (!flat || flat->kind != JK::Index) return std::nullopt;
  const JN* key = bare(flat->b.get());
  if (!key || key->kind != JK::String) return std::nullopt;
  return key->str;
}

// w: strip a Create/New/Make/Build constructor prefix.
std::optional<S> strip_ctor(const S& name) {
  static const char16_t* const prefixes[] = {u"Create", u"New", u"Make", u"Build"};
  for (const char16_t* prefix : prefixes) {
    const S word(prefix);
    if (!(name.size() <= word.size()) && name.compare(0, word.size(), word) == 0 &&
        is_upper(name[word.size()])) {
      return name.substr(word.size());
    }
  }
  return std::nullopt;
}

// x: the Title/Name string field of a table literal.
std::optional<S> table_title(const JN* node) {
  const JN* flat = bare(node);
  if (!flat || flat->kind != JK::Table) return std::nullopt;
  for (const char16_t* field : {u"Title", u"Name"}) {
    for (const auto& entry : flat->list) {
      if (!entry || !entry->ekey) continue;
      const JN* key = bare(entry->a.get());
      if (!key || key->kind != JK::String || key->str != field) continue;
      const JN* value = bare(entry->b.get());
      if (value && value->kind == JK::String) return value->str;
    }
  }
  return std::nullopt;
}

constexpr std::size_t kMaxSpelledWords = 2;

// aa: the spelled first argument (at most two words).
std::optional<S> first_arg_word(const std::vector<NP>& args) {
  if (args.empty()) return std::nullopt;
  const JN* first = bare(args[0].get());
  std::optional<S> text;
  if (first && first->kind == JK::String) text = first->str;
  else text = table_title(args[0].get());
  if (!text) return std::nullopt;
  const std::vector<S> parts = segments(*text);
  if (parts.empty() || parts.size() > kMaxSpelledWords) return std::nullopt;
  S joined;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i) joined += u" ";
    joined += parts[i];
  }
  return joined;
}

// ab: the string key of a table entry.
std::optional<S> entry_key(const JN* entry) {
  if (!entry || !entry->ekey) return std::nullopt;
  const JN* key = bare(entry->a.get());
  if (!key || key->kind != JK::String) return std::nullopt;
  return key->str;
}

constexpr std::size_t kMaxFieldWords = 2;

// ae: the Title/Name/Flag word of a table.
std::optional<S> field_word(const JN* table) {
  const JN* flat = bare(table);
  if (!flat || flat->kind != JK::Table) return std::nullopt;
  for (const char16_t* field : {u"Title", u"Name", u"Flag"}) {
    for (const auto& entry : flat->list) {
      const auto key = entry_key(entry.get());
      if (!key || *key != field) continue;
      const JN* value = bare(entry->b.get());
      if (!value || value->kind != JK::String) continue;
      const std::vector<S> parts = segments(value->str);
      if (parts.empty() || parts.size() > kMaxFieldWords) continue;
      S joined;
      for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i) joined += u" ";
        joined += parts[i];
      }
      return joined;
    }
  }
  return std::nullopt;
}

struct Callback {
  std::optional<S> word;
  JN* fn = nullptr;
};

// af: tables whose callback fields hold function literals.
std::vector<Callback> callback_tables(JN& root) {
  static const std::set<S> names = {u"Callback", u"OnCallback",  u"OnChanged", u"OnChange",
                                    u"OnClick",   u"OnToggle",    u"OnFocusLost"};
  std::vector<Callback> out;
  js::walk(root, [&](JN* node, js::WalkEdge*) {
    if (node->kind != JK::Table) return;
    for (const auto& entry : node->list) {
      const auto key = entry_key(entry.get());
      if (!key || !names.count(*key)) continue;
      const JN* value = bare(entry->b.get());
      if (!value || value->kind != JK::Function) continue;
      out.push_back(Callback{field_word(node), const_cast<JN*>(value)});
    }
  });
  return out;
}

// ag: the single global binding whose writes are all names inside the subtree.
const Binding* single_global(JN& root) {
  std::set<const Binding*> declared;
  js::walk(root, [&](JN* node, js::WalkEdge*) {
    for (Binding* binding : node->bindings) declared.insert(binding);
    if ((node->kind == JK::LocalFunction || node->kind == JK::NumericFor) && node->binding) {
      declared.insert(node->binding);
    }
  });
  std::set<const JN*> names;
  js::collect(root, [&](JN& node) {
    if (node.kind == JK::Name) {
      names.insert(&node);
      return true;
    }
    return false;
  });
  std::set<const Binding*> candidates;
  for (const JN* name : names) {
    const Binding* binding = name->binding;
    if (!binding || !is_own(binding) || declared.count(binding)) continue;
    const auto& writes = binding->writes;
    if (writes.empty()) continue;
    bool all_inside = true;
    for (const JN* write : writes) {
      if (!names.count(write)) all_inside = false;
    }
    if (all_inside) candidates.insert(binding);
  }
  return candidates.size() == 1 ? *candidates.begin() : nullptr;
}

const std::set<S> kLoaders = {u"loadstring", u"load"};
const std::set<S> kUrlNoise = {
    u"raw",    u"main",   u"master", u"latest", u"download", u"releases", u"release",
    u"blob",   u"refs",   u"heads",  u"tags",   u"archive",  u"files",    u"file",
    u"lua",    u"init",   u"source", u"dl",     u"api",      u"v1",       u"v2"};

S lower_ascii(S text) {
  for (char16_t& c : text) {
    if (is_upper(c)) c = static_cast<char16_t>(c - u'A' + u'a');
  }
  return text;
}

// aj: the last meaningful path segment of a URL.
std::optional<S> url_word(const S& url) {
  S no_query = url;
  const std::size_t question = no_query.find(u'?');
  if (question != S::npos) no_query = no_query.substr(0, question);
  const std::size_t hash = no_query.find(u'#');
  if (hash != S::npos) no_query = no_query.substr(0, hash);
  const std::size_t scheme = no_query.find(u"://");
  const S host_part = scheme == S::npos ? no_query : no_query.substr(scheme + 3);
  std::vector<S> parts;
  std::size_t at = 0;
  while (at <= host_part.size()) {
    const std::size_t slash = host_part.find(u'/', at);
    const S piece = host_part.substr(at, slash == S::npos ? S::npos : slash - at);
    if (!piece.empty()) parts.push_back(piece);
    if (slash == S::npos) break;
    at = slash + 1;
  }
  for (std::size_t i = parts.size(); i-- > 1;) {
    const std::size_t dot = parts[i].find(u'.');
    const S segment = dot == S::npos ? parts[i] : parts[i].substr(0, dot);
    if (segment.empty() || kUrlNoise.count(lower_ascii(segment))) continue;
    const auto word = spell(segment);
    if (word) return word;
  }
  return std::nullopt;
}

// ak: `loadstring("https://...")()` → the URL word.
std::optional<S> loader_url_word(const JN* node) {
  const JN* call = bare(node);
  if (!call || call->kind != JK::Call || !call->list.empty()) return std::nullopt;
  const JN* inner = bare(call->a.get());
  if (!inner || inner->kind != JK::Call) return std::nullopt;
  const JN* callee = bare(inner->a.get());
  if (!callee || callee->kind != JK::Name || is_own(callee->binding) ||
      !kLoaders.count(callee->str)) {
    return std::nullopt;
  }
  std::optional<S> found;
  js::walk(const_cast<JN&>(*call), [&](JN* node, js::WalkEdge*) {
    if (found) return;
    if (node->kind == JK::String && node->str.find(u"://") != S::npos) found = node->str;
  });
  if (!found) return std::nullopt;
  return url_word(*found);
}

const std::map<S, std::vector<S>> kBoolOrder = {
    {u"and", {u"rhs", u"lhs"}},
    {u"or", {u"lhs", u"rhs"}},
};

// am: the spelled word suggested by an expression.
std::optional<S> expr_word(const JN* expr);

std::optional<S> expr_word(const JN* expr) {
  const JN* node = bare(expr);
  if (!node) return std::nullopt;
  if (node->kind == JK::Binary) {
    const auto found = kBoolOrder.find(node->str);
    if (found == kBoolOrder.end()) return std::nullopt;
    for (const S& side : found->second) {
      const auto word = expr_word(side == u"lhs" ? node->a.get() : node->b.get());
      if (word) return word;
    }
    return std::nullopt;
  }
  if (node->kind == JK::Call || node->kind == JK::MethodCall) {
    const auto& args = node->list;
    const auto from_loader = loader_url_word(node);
    if (from_loader) return from_loader;
    const auto method = node->kind == JK::MethodCall ? strip_ctor(node->str) : std::nullopt;
    const auto first = first_arg_word(args);
    if (method) {
      const S prefix = first ? *first + u" " + *method : *method;
      const auto word = spell(prefix);
      if (word) return word;
    }
    if (args.size() == 1) {
      const auto word = spelled_of(args[0].get());
      if (word) return word;
    }
    if (node->kind == JK::MethodCall) {
      if (first && table_title(args[0].get())) {
        const auto word = spell(*first + u" " + node->str);
        if (word) return word;
      }
      return spell(node->str);
    }
    const JN* base = bare(node->a.get());
    const JN* owner = base && base->kind == JK::Index ? bare(base->a.get()) : nullptr;
    if (owner && owner->kind == JK::Name && !is_own(owner->binding)) {
      return spell(strip_digits(owner->str));
    }
    return std::nullopt;
  }
  if (node->kind == JK::Index) {
    const auto key = index_key(node);
    if (key) return spell(*key);
    return std::nullopt;
  }
  if (node->kind == JK::Name && !is_own(node->binding)) return spell(node->str);
  return std::nullopt;
}

// ao: the event key of `...:Connect(...)`.
std::optional<S> connect_key(const JN* node) {
  const JN* call = bare(node);
  if (!call || call->kind != JK::MethodCall || call->str != u"Connect") return std::nullopt;
  return index_key(call->a.get());
}

const std::map<S, S> kEvents = {
    {u"InputBegan", u"input"},        {u"InputChanged", u"input"},
    {u"InputEnded", u"input"},        {u"PlayerAdded", u"player"},
    {u"PlayerRemoving", u"player"},   {u"CharacterAdded", u"character"},
    {u"CharacterRemoving", u"character"}, {u"ChildAdded", u"child"},
    {u"ChildRemoved", u"child"},      {u"DescendantAdded", u"descendant"},
    {u"DescendantRemoving", u"descendant"}, {u"Touched", u"part"},
    {u"TouchEnded", u"part"},         {u"Chatted", u"message"},
    {u"Heartbeat", u"delta"},         {u"Stepped", u"delta"},
    {u"RenderStepped", u"delta"},     {u"PromptButtonHoldBegan", u"player"},
};

const std::map<S, std::vector<S>> kIterators = {
    {u"ipairs", {u"index", u"value"}}, {u"pairs", {u"key", u"value"}},
    {u"next", {u"key", u"value"}},     {u"gmatch", {u"match"}},
    {u"gfind", {u"match"}},            {u"lines", {u"line"}},
};

// aq: the iterator/function name of a call's first argument.
std::optional<S> callee_name(const std::vector<NP>& args) {
  if (args.empty()) return std::nullopt;
  const JN* first = bare(args[0].get());
  if (!first) return std::nullopt;
  if (first->kind == JK::MethodCall) return first->str;
  if (first->kind == JK::Call) {
    const JN* base = bare(first->a.get());
    if (!base) return std::nullopt;
    if (base->kind == JK::Name) return is_own(base->binding) ? std::nullopt : std::optional<S>(base->str);
    return index_key(base);
  }
  if (first->kind == JK::Name && !is_own(first->binding)) return first->str;
  return std::nullopt;
}

const std::map<S, std::vector<S>> kMetamethods = {
    {u"__index", {u"object", u"key"}},     {u"__newindex", {u"object", u"key", u"value"}},
    {u"__call", {u"object"}},              {u"__tostring", {u"object"}},
    {u"__len", {u"object"}},               {u"__unm", {u"object"}},
    {u"__gc", {u"object"}},                {u"__close", {u"object"}},
    {u"__add", {u"lhs", u"rhs"}},          {u"__sub", {u"lhs", u"rhs"}},
    {u"__mul", {u"lhs", u"rhs"}},          {u"__div", {u"lhs", u"rhs"}},
    {u"__idiv", {u"lhs", u"rhs"}},         {u"__mod", {u"lhs", u"rhs"}},
    {u"__pow", {u"lhs", u"rhs"}},          {u"__concat", {u"lhs", u"rhs"}},
    {u"__eq", {u"lhs", u"rhs"}},           {u"__lt", {u"lhs", u"rhs"}},
    {u"__le", {u"lhs", u"rhs"}},
};

struct MethodBinding {
  S key;
  JN* fn = nullptr;
};

// as: string-keyed function values (table fields, index assignments, function declarations).
std::vector<MethodBinding> method_values(JN& root) {
  std::vector<MethodBinding> out;
  const auto record = [&](const JN* key, JN* value) {
    const JN* key_node = bare(key);
    const JN* fn = bare(value);
    if (key_node && key_node->kind == JK::String && fn && fn->kind == JK::Function) {
      out.push_back(MethodBinding{key_node->str, const_cast<JN*>(fn)});
    }
  };
  js::walk(root, [&](JN* node, js::WalkEdge*) {
    if (node->kind == JK::Table) {
      for (const auto& entry : node->list) {
        if (!entry || !entry->ekey) continue;
        record(entry->a.get(), entry->b.get());
      }
    } else if (node->kind == JK::Assignment) {
      if (node->list2.size() != node->list.size()) return;
      for (std::size_t i = 0; i < node->list.size(); ++i) {
        const JN* target = bare(node->list[i].get());
        if (target && target->kind == JK::Index) record(target->b.get(), node->list2[i].get());
      }
    } else if (node->kind == JK::FunctionDeclaration && !node->ee) {
      const JN* target = bare(node->a.get());
      if (target && target->kind == JK::Index) record(target->b.get(), node->b.get());
    }
  });
  return out;
}

struct Scan {
  std::map<const JN*, JN*> fields;   // value expression → key expression
  std::set<const JN*> called;        // call bases
  std::map<const Binding*, std::vector<JN*>> steps;  // binding → assigned expressions (null allowed)
};

// at: the field/call/step scan used by au/av/ay.
Scan scan_uses(JN& root) {
  Scan out;
  js::walk(root, [&](JN* node, js::WalkEdge*) {
    if (node->kind == JK::Table) {
      for (const auto& entry : node->list) {
        if (!entry || !entry->ekey) continue;
        const JN* value = bare(entry->b.get());
        const JN* key = bare(entry->a.get());
        if (value && key) out.fields[value] = const_cast<JN*>(key);
      }
    } else if (node->kind == JK::Call) {
      const JN* base = bare(node->a.get());
      if (base) out.called.insert(base);
    } else if (node->kind == JK::Assignment) {
      const bool paired = node->list2.size() == node->list.size();
      for (std::size_t i = 0; i < node->list.size(); ++i) {
        JN* value = paired ? const_cast<JN*>(bare(node->list2[i].get())) : nullptr;
        JN* target = const_cast<JN*>(bare(node->list[i].get()));
        if (target && target->kind == JK::Name && target->binding) {
          out.steps[target->binding].push_back(value);
        }
        if (!paired || !target || target->kind != JK::Index) continue;
        if (value) out.fields[value] = const_cast<JN*>(target->b.get());
      }
    }
  });
  return out;
}

// au: the single field name every read of the binding goes through.
std::optional<S> field_reads(JN& root, const Binding* binding, const Scan& scan) {
  const auto& reads = binding->reads;
  if (reads.empty()) return std::nullopt;
  std::size_t mapped = 0;
  std::set<S> keys;
  for (const JN* read : reads) {
    const auto found = scan.fields.find(read);
    if (found == scan.fields.end()) continue;
    mapped += 1;
    const JN* key = found->second;
    if (key && key->kind == JK::String) keys.insert(key->str);
  }
  if (mapped != reads.size() || keys.size() != 1) return std::nullopt;
  return spell(*keys.begin());
}

// av: every read of the binding is a call base.
bool called_reads(const Binding* binding, const Scan& scan) {
  const auto& reads = binding->reads;
  if (reads.empty()) return false;
  std::size_t hits = 0;
  for (const JN* read : reads) {
    if (scan.called.count(read)) hits += 1;
  }
  return hits == reads.size();
}

struct AccumOps {
  std::optional<S> count;
  std::optional<S> total;
};

const std::map<S, AccumOps> kAccum = {
    {u"+", AccumOps{u"count", u"total"}},
    {u"..", AccumOps{std::nullopt, u"text"}},
};

// ay: the accumulate counter word for a `x = x op y` binding.
std::optional<S> accum_word(JN& root, const Binding* binding, const S& op, const Scan& scan) {
  const auto ops = kAccum.find(op);
  if (ops == kAccum.end()) return std::nullopt;
  auto steps_found = scan.steps.find(binding);
  static const std::vector<JN*> kNone;
  const std::vector<JN*>& steps = steps_found == scan.steps.end() ? kNone : steps_found->second;
  std::size_t counted = 0;
  std::size_t ones = 0;
  std::size_t other = 0;
  for (JN* step : steps) {
    if (!step || step->kind != JK::Binary || step->str != op) {
      other += 1;
      continue;
    }
    const JN* lhs = bare(step->a.get());
    const JN* rhs = bare(step->b.get());
    const JN* rest = nullptr;
    if (lhs && lhs->kind == JK::Name && lhs->binding == binding) rest = rhs;
    else if (rhs && rhs->kind == JK::Name && rhs->binding == binding) rest = lhs;
    if (!rest) {
      other += 1;
      continue;
    }
    counted += 1;
    if (rest->kind == JK::Number && rest->num == 1) ones += 1;
  }
  if (!counted || other) return std::nullopt;
  if (ones == counted) return ops->second.count;
  return ops->second.total;
}

// az: the suggest pass.
std::map<const Binding*, S> suggest(JN& root) {
  std::map<const Binding*, S> out;
  const auto put = [&](const Binding* binding, const S& word) {
    if (word.empty() || !binding || !is_own(binding) || out.count(binding)) return;
    out[binding] = word;
  };
  // pass 1: `x.Name = <spelled>` seeds the owner's word.
  std::map<const Binding*, S> seeded;
  js::walk(root, [&](JN* node, js::WalkEdge*) {
    if (node->kind != JK::Assignment) return;
    if (node->list2.size() != node->list.size()) return;
    for (std::size_t i = 0; i < node->list.size(); ++i) {
      const JN* target = bare(node->list[i].get());
      if (!target || target->kind != JK::Index) continue;
      const auto key = index_key(target);
      if (!key || *key != u"Name") continue;
      const JN* owner = bare(target->a.get());
      if (!owner || owner->kind != JK::Name || !is_own(owner->binding)) continue;
      const auto word = spelled_of(node->list2[i].get());
      if (word && !seeded.count(owner->binding)) seeded[owner->binding] = *word;
    }
  });
  for (const auto& entry : seeded) put(entry.first, entry.second);
  // pass 2: declaration/assignment/loop/callback hints.
  js::walk(root, [&](JN* node, js::WalkEdge*) {
    if (node->kind == JK::LocalDeclaration) {
      if (node->list.size() != node->names.size()) return;
      for (std::size_t i = 0; i < node->bindings.size() && i < node->list.size(); ++i) {
        put(node->bindings[i], expr_word(node->list[i].get()).value_or(S()));
      }
    } else if (node->kind == JK::Assignment) {
      if (node->list2.size() != node->list.size()) return;
      for (std::size_t i = 0; i < node->list.size(); ++i) {
        const JN* target = bare(node->list[i].get());
        if (!target || target->kind != JK::Name || !target->binding) continue;
        put(target->binding, expr_word(node->list2[i].get()).value_or(S()));
      }
    } else if (node->kind == JK::GenericFor) {
      const auto name = callee_name(node->list);
      std::vector<S> params;
      if (name) {
        const auto found = kIterators.find(*name);
        if (found != kIterators.end()) params = found->second;
      }
      for (std::size_t i = 0; i < node->bindings.size(); ++i) {
        if (i < params.size()) put(node->bindings[i], params[i]);
      }
    } else if (node->kind == JK::MethodCall) {
      const auto key = connect_key(node);
      if (!key) return;
      const auto found = kEvents.find(*key);
      if (found == kEvents.end()) return;
      for (const auto& arg : node->list) {
        const JN* fn = bare(arg.get());
        if (!fn || fn->kind != JK::Function) continue;
        if (!fn->names.empty() && fn->names[0] == u"self") continue;
        if (!fn->bindings.empty()) put(fn->bindings[0], found->second);
      }
    }
  });
  // callbacks: `Callback = function` fields and the table's own global.
  for (const Callback& callback : callback_tables(root)) {
    if (!callback.fn->names.empty() && callback.fn->names[0] == u"self") continue;
    if (!callback.fn->bindings.empty()) put(callback.fn->bindings[0], u"value");
    if (callback.word) {
      const auto word = spell(*callback.word);
      if (word) put(single_global(*callback.fn), *word);
    }
  }
  // metamethod tables: `__index = function(object, key) ...`.
  for (const MethodBinding& method : method_values(root)) {
    const auto found = kMetamethods.find(method.key);
    if (found == kMetamethods.end()) continue;
    const auto& params = found->second;
    for (std::size_t i = 0; i < method.fn->bindings.size() && i < params.size(); ++i) {
      put(method.fn->bindings[i], params[i]);
    }
  }
  // accumulate counters: `count = count + 1` style declarations.
  std::map<const Binding*, S> accumulators;
  js::walk(root, [&](JN* node, js::WalkEdge*) {
    if (node->kind != JK::LocalDeclaration) return;
    if (node->list.size() != node->names.size()) return;
    for (std::size_t i = 0; i < node->bindings.size() && i < node->list.size(); ++i) {
      const JN* value = bare(node->list[i].get());
      if (!value || !is_own(node->bindings[i])) continue;
      std::optional<S> op;
      if (value->kind == JK::Number && value->num == 0) op = u"+";
      else if (value->kind == JK::String && value->str.empty()) op = u"..";
      if (op) accumulators[node->bindings[i]] = *op;
    }
  });
  // the remaining un-named bindings, decided with one shared scan.
  std::vector<std::pair<const Binding*, bool>> pending;
  js::walk(root, [&](JN* node, js::WalkEdge*) {
    const bool in_function = node->kind == JK::Function;
    if (!in_function && node->kind != JK::LocalDeclaration && node->kind != JK::LocalFunction) {
      return;
    }
    for (Binding* binding : node->bindings) {
      if (binding && is_own(binding) && !out.count(binding)) pending.emplace_back(binding, in_function);
    }
    if ((node->kind == JK::LocalFunction || node->kind == JK::NumericFor) && node->binding &&
        is_own(node->binding) && !out.count(node->binding)) {
      // flow.js h: local functions are not collected for the call-based `fn` word (they take `f`).
      pending.emplace_back(node->binding, false);
    }
  });
  if (!pending.empty()) {
    const Scan scan = scan_uses(root);
    for (const auto& entry : pending) {
      const Binding* binding = entry.first;
      const auto from_field = field_reads(root, binding, scan);
      if (from_field) {
        put(binding, *from_field);
        continue;
      }
      if (entry.second && called_reads(binding, scan)) {
        put(binding, u"fn");
        continue;
      }
      const auto accum = accumulators.find(binding);
      if (accum != accumulators.end()) {
        const auto word = accum_word(root, binding, accum->second, scan);
        if (word) put(binding, *word);
      }
    }
  }
  return out;
}

// ba: the allocator — keep the suggested word, else word2, word3, ...
using UsedNames = std::set<S>;
S allocate(UsedNames& used, const S& word) {
  if (!used.count(word) && plain(word)) {
    used.insert(word);
    return word;
  }
  for (long n = 2; n < 100000; ++n) {
    S candidate = word;
    for (char ch : std::to_string(n)) candidate.push_back(static_cast<char16_t>(ch));
    if (!used.count(candidate) && plain(candidate)) {
      used.insert(candidate);
      return candidate;
    }
  }
  throw std::runtime_error("names: candidate pool exhausted");
}

}  // namespace

// flow.js bd.plan: pick a name per category binding (suggested word when free).
// The caller (bd.run via `ctx.resolve()`) must have resolved the chunk; the bindings stay live.
void plan_names(JN& chunk, std::map<const Binding*, S>& chosen, std::size_t& described) {
  const std::map<const Binding*, S> suggestions = suggest(chunk);
  const std::set<S> reserved = js::reserved_names(chunk);
  UsedNames used = reserved;  // shared by the namer and the allocator
  js::Namer namer(used);
  const auto order = js::categories(chunk);
  described = 0;
  for (const auto& entry : order) {
    const Binding* binding = entry.first;
    const auto suggested = suggestions.find(binding);
    // flow.js: the suggested word wins unless it is reserved; the allocator uniquifies it.
    if (suggested != suggestions.end() && !reserved.count(suggested->second)) {
      chosen[binding] = allocate(used, suggested->second);
      described += 1;
    } else {
      chosen[binding] = namer.next(entry.second);
    }
  }
}

void run(engine::Context& ctx) {
  ctx.resolve();
  std::map<const Binding*, S> chosen;
  std::size_t described = 0;
  plan_names(ctx.chunk(), chosen, described);
  if (chosen.empty()) return;
  const std::size_t mentions = js::apply_plan(ctx.chunk(), chosen);
  ctx.resolve();
  ctx.note("named " + std::to_string(described) + " local(s) from the code",
           static_cast<long>(described));
  ctx.bump("name.described", static_cast<long>(described));
  ctx.bump("name.bindings", static_cast<long>(chosen.size()));
  ctx.bump("name.mentions", static_cast<long>(mentions));
}

}  // namespace name10
}  // namespace prometheus
