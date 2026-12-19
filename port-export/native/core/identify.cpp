#include "identify.hpp"

#include "lexer.hpp"

#include <array>
#include <cstring>
#include <string>
#include <optional>
#include <regex>
#include <set>

namespace prometheus {
namespace identify {
namespace {

using js::JK;
using js::JN;
using js::NP;
using js::S;

// flow.js `k`: the whole-token word test of the gap check. JavaScript compares full strings
// lexicographically, so multi-character tokens keep that quirk ("Players" passes, "__index"
// does not).
bool wordish(const S& text) {
  if (text.empty()) return false;
  return (text >= u"a" && text <= u"z") || (text >= u"A" && text <= u"Z") ||
         (text >= u"0" && text <= u"9") || text == u"_";
}

bool digit(char16_t c) { return c >= u'0' && c <= u'9'; }

S u16(long value) {
  const std::string digits = std::to_string(value);
  return S(digits.begin(), digits.end());
}

// Violations are stored as UTF-8 (all messages are ASCII), matching Report::reasons.
std::string narrow(const S& text) {
  return std::string(text.begin(), text.end());
}

// flow.js `z`: a printable description of a character (first code unit).
S describe(const S& text) {
  if (text.empty()) return u"''";
  const char16_t c = text[0];
  if (c < 32 || c > 126) return u"byte " + u16(static_cast<unsigned>(c));
  return S(u"'") + text.substr(0, 1) + u"'";
}

using Violation = std::function<void(S)>;

// ---- flow.js x/y: string escape auditing ------------------------------------------------------

struct EscapeStyle {
  bool printable_literal = false;  // style 0 takes its literals from {" ", "-", "~"}
  std::array<bool, 128> named{};
  std::array<bool, 256> numeric_ok{};
};

const EscapeStyle& style_printable() {
  static const EscapeStyle style = [] {
    EscapeStyle out;
    out.printable_literal = true;
    for (char16_t c : {u'n', u'r', u't', u'a', u'b', u'v', u'"', u'\''}) out.named[c] = true;
    for (int v : {7, 8, 9, 10, 11, 13, 32, 34, 39, 45, 126}) out.numeric_ok[v] = true;
    return out;
  }();
  return style;
}

const EscapeStyle& style_source() {
  static const EscapeStyle style = [] {
    EscapeStyle out;
    for (char16_t c : {u'\\', u'n', u'r', u'"', u'\''}) out.named[c] = true;
    for (int v = 0; v < 256; ++v) {
      out.numeric_ok[static_cast<std::size_t>(v)] = v < 32 ? (v != 10 && v != 13) : v > 126;
    }
    return out;
  }();
  return style;
}

struct EscapeError {
  std::size_t at = 0;
  S message;
};

struct EscapeCounts {
  long Ne = 0;
  long Ce = 0;
  long le = 0;
};

// flow.js x: audit the body of a double-quoted string against one style.
bool check_escapes(const S& text, const EscapeStyle& style, EscapeCounts& out, EscapeError& error) {
  const std::size_t end = text.size() - 1;
  std::size_t at = 1;
  while (at < end) {
    const char16_t c = text[at];
    if (c != u'\\') {
      bool literal_ok;
      if (style.printable_literal) {
        literal_ok = c == u' ' || c == u'-' || c == u'~';
      } else {
        literal_ok = c >= 32 && c <= 126 && c != u'\\' && c != u'"' && c != u'\'';
      }
      if (!literal_ok) {
        error = {at, u"unescaped " + describe(S(1, c)) + u" in string"};
        return false;
      }
      out.Ne += 1;
      at += 1;
      continue;
    }
    const char16_t next = at + 1 < text.size() ? text[at + 1] : u'\0';
    if (next < 128 && style.named[next]) {
      out.Ce += 1;
      at += 2;
      continue;
    }
    if (!digit(next)) {
      error = {at, u"invalid escape \\" + S(1, next)};
      return false;
    }
    if (at + 3 >= text.size() || !digit(text[at + 2]) || !digit(text[at + 3])) {
      error = {at, u"short decimal escape"};
      return false;
    }
    const S digits = text.substr(at + 1, 3);
    long value = 0;
    for (char16_t c : digits) value = value * 10 + (c - u'0');
    if (value > 255) {
      error = {at, u"decimal escape > 255 (\\" + digits + u")"};
      return false;
    }
    if (!style.numeric_ok[static_cast<std::size_t>(value)]) {
      error = {at, u"redundant byte escape \\" + digits};
      return false;
    }
    out.le += 1;
    at += 4;
  }
  return true;
}

// flow.js y: audit one raw string token.
void check_string(const S& text, Counts& counts, const Violation& violation) {
  if (text.empty() || text[0] != u'"') {
    violation(!text.empty() && text[0] == u'[' ? S(u"bracket string") : S(u"single-quoted string"));
    return;
  }
  std::optional<EscapeError> best;
  const EscapeStyle* styles[2] = {&style_printable(), &style_source()};
  for (const EscapeStyle* style : styles) {
    EscapeCounts local;
    EscapeError error;
    if (check_escapes(text, *style, local, error)) {
      counts.Ne += local.Ne;
      counts.Ce += local.Ce;
      counts.le += local.le;
      if (local.le > 0) counts.un += 1;
      return;
    }
    if (!best || error.at > best->at) best = error;
  }
  violation(best->message);
}

// flow.js aa: audit one raw number token.
void check_number(const S& text, bool after_minus, Counts& counts, const Violation& violation) {
  S lower;
  S upper;
  lower.reserve(text.size());
  upper.reserve(text.size());
  for (char16_t c : text) {
    lower.push_back(c >= u'A' && c <= u'Z' ? static_cast<char16_t>(c - u'A' + u'a') : c);
    upper.push_back(c >= u'a' && c <= u'z' ? static_cast<char16_t>(c - u'a' + u'A') : c);
  }
  if (lower.rfind(u"0x", 0) == 0) {
    if (text != lower && text != upper) counts.Fe += 1;
    return;
  }
  if (lower.rfind(u"0b", 0) == 0) {
    violation(u"binary literal");
    return;
  }
  if (text != lower) {
    violation(u"uppercase in number " + text);
    return;
  }
  if (!text.empty() && text.back() == u'.') {
    violation(u"trailing decimal point in " + text);
    return;
  }
  if (text.size() > 1 && text[0] == u'0' && digit(text[1])) {
    violation(u"zero-padded number " + text);
    return;
  }
  if (lower.rfind(u"0.", 0) == 0 && !after_minus) {
    violation(u"leading zero in " + text);
  }
}

// flow.js ac: the gap between two tokens.
void check_gap(const S& gap, const S& previous_text, const S& current_text,
               const Violation& violation) {
  if (gap.empty()) return;
  if (gap != u" ") {
    if (gap.find(u"--") != S::npos) violation(u"comment");
    else if (gap.find(u'\n') != S::npos || gap.find(u'\r') != S::npos) violation(u"newline");
    else if (gap.find(u'\t') != S::npos) violation(u"tab character");
    else violation(u"excess whitespace");
    return;
  }
  if (!wordish(previous_text) && !wordish(current_text.substr(0, 1))) {
    violation(u"unexpected space between " + describe(previous_text) + u" and " +
              describe(current_text.substr(0, 1)));
  }
}

constexpr long kMaxViolations = 12;

// flow.js ad: the lexical scan.
Scan scan_source(const S& source) {
  Scan out;
  const Violation violation = [&](S message) {
    if (out.violations.size() < static_cast<std::size_t>(kMaxViolations)) {
      out.violations.push_back(narrow(message));
    }
  };
  std::vector<Token> all;
  try {
    all = lex(source);
  } catch (...) {
    violation(u"lexer error");
    out.truncated = true;
    return out;
  }
  std::vector<Token> tokens;
  tokens.reserve(all.size());
  for (const Token& token : all) {
    if (token.kind != TokenKind::comment) tokens.push_back(token);
  }
  struct Frame {
    char16_t ch;
    bool comma = false;
    bool semi = false;
    bool mixed = false;
  };
  std::vector<Frame> stack;
  long pending_frame = -1;  // index into `stack`, -1 for the reference's null frame
  bool pending = false;
  const Token* previous = nullptr;
  S previous_text;
  std::size_t gap_start = 0;
  const std::size_t size = source.size();
  const std::size_t count = tokens.size();
  for (std::size_t i = 0;; ++i) {
    const bool eof = i >= count;
    const std::size_t begin = eof ? size : tokens[i].begin;
    const std::size_t end = eof ? size : tokens[i].end;
    const S text = eof ? S() : source.substr(begin, end - begin);
    const S gap = source.substr(gap_start, begin - gap_start);
    if (!previous || eof) out.counts.banner += static_cast<long>(gap.size());
    else check_gap(gap, previous_text, text, violation);
    if (pending) {
      const bool after_open = !eof && tokens[i].kind == TokenKind::symbol && text == u"(";
      if (!after_open) {
        if (pending_frame >= 0 && stack[static_cast<std::size_t>(pending_frame)].ch == u'{') {
          Frame& frame = stack[static_cast<std::size_t>(pending_frame)];
          out.counts.ln += 1;
          frame.semi = true;
          if (frame.comma && !frame.mixed) {
            frame.mixed = true;
            out.counts.qe += 1;
          }
        } else {
          violation(u"unexpected ';'");
        }
      }
      pending = false;
    }
    if (eof) break;
    const Token& token = tokens[i];
    out.counts.tokens += 1;
    if (token.kind == TokenKind::string_literal) {
      out.counts.strings += 1;
      check_string(text, out.counts, violation);
    } else if (token.kind == TokenKind::number) {
      out.counts.numbers += 1;
      const bool after_minus =
          previous && previous->kind == TokenKind::symbol &&
          source.substr(previous->begin, previous->end - previous->begin) == u"-";
      check_number(text, after_minus, out.counts, violation);
    } else if (token.kind == TokenKind::symbol) {
      if (text == u"(" || text == u"[" || text == u"{") {
        stack.push_back({text[0], false, false, false});
      } else if (text == u")" || text == u"]" || text == u"}") {
        if (!stack.empty()) stack.pop_back();
      } else if (text == u";") {
        pending = true;
        pending_frame = stack.empty() ? -1 : static_cast<long>(stack.size()) - 1;
      } else if (text == u",") {
        if (!stack.empty() && stack.back().ch == u'{') {
          stack.back().comma = true;
          if (stack.back().semi && !stack.back().mixed) {
            stack.back().mixed = true;
            out.counts.qe += 1;
          }
        }
      }
    }
    if (static_cast<long>(out.violations.size()) >= kMaxViolations) {
      out.truncated = true;
      return out;
    }
    previous = &tokens[i];
    previous_text = text;
    gap_start = end;
  }
  out.truncated = false;
  return out;
}

// ---- flow.js ae: the local-name survey --------------------------------------------------------

struct NameStats {
  long declared = 0;
  long kt = 0;        // names starting with a letter
  long short_ = 0;    // one or two characters
  long shadowed = 0;
  long breadth = 0;   // distinct single-letter names
};

bool first_is_letter(const S& name) {
  if (name.empty()) return false;
  const char16_t c = name[0];
  return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z');
}

bool scoped_kind(JK kind) {
  return kind == JK::Function || kind == JK::Block || kind == JK::NumericFor ||
         kind == JK::GenericFor || kind == JK::Repeat;
}

void count_name(const S& name, std::vector<std::set<S>>& scopes, std::set<S>& breadth,
                NameStats& out) {
  if (name.empty()) return;
  out.declared += 1;
  if (first_is_letter(name)) out.kt += 1;
  if (name.size() <= 2) out.short_ += 1;
  if (name.size() == 1) breadth.insert(name);
  for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) {
    if (it->count(name)) {
      out.shadowed += 1;
      break;
    }
  }
  scopes.back().insert(name);
}

void survey_names(JN& node, std::vector<std::set<S>>& scopes, std::set<S>& breadth,
                  NameStats& out) {
  const bool push = scoped_kind(node.kind);
  if (push) scopes.emplace_back();
  switch (node.kind) {
    case JK::Function:
      for (const S& name : node.names) count_name(name, scopes, breadth, out);
      break;
    case JK::LocalDeclaration:
      for (const S& name : node.names) count_name(name, scopes, breadth, out);
      break;
    case JK::LocalFunction:
      count_name(node.str, scopes, breadth, out);
      break;
    case JK::NumericFor:
      count_name(node.str, scopes, breadth, out);
      break;
    case JK::GenericFor:
      for (const S& name : node.names) count_name(name, scopes, breadth, out);
      break;
    default:
      break;
  }
  js::for_each_child(node, [&](NP& child) { survey_names(*child, scopes, breadth, out); });
  if (push) scopes.pop_back();
}

NameStats name_stats(JN& root) {
  NameStats out;
  std::vector<std::set<S>> scopes(1);
  std::set<S> breadth;
  survey_names(root, scopes, breadth, out);
  out.breadth = static_cast<long>(breadth.size());
  return out;
}

// ---- flow.js ah/ai/ak/ao/aq: the shape survey -------------------------------------------------

const JN* unparen(const JN* node) {
  while (node && node->kind == JK::Paren) node = node->a.get();
  return node;
}

// flow.js ah: the vararg wrapper `return (function(...) ... end)(...)`.
bool vararg_wrapper(const JN* statement) {
  if (!statement || statement->kind != JK::Return || statement->list.size() != 1) return false;
  const JN* call = unparen(statement->list[0].get());
  if (!call || call->kind != JK::Call || call->list.size() != 1) return false;
  if (unparen(call->list[0].get())->kind != JK::Vararg) return false;
  const JN* fn = unparen(call->a.get());
  return fn && fn->kind == JK::Function && fn->w && fn->names.empty();
}

// flow.js ai: the constant-table rotation loop.
bool rotation_loop(const JN* statement) {
  if (!statement || statement->kind != JK::GenericFor || statement->list.size() != 1 ||
      statement->names.size() != 2) {
    return false;
  }
  const JN* call = unparen(statement->list[0].get());
  if (!call || call->kind != JK::Call || call->list.size() != 1) return false;
  const JN* base = unparen(call->a.get());
  if (!base || base->kind != JK::Name || base->str != u"ipairs") return false;
  const JN* table = unparen(call->list[0].get());
  if (!table || table->kind != JK::Table || table->list.size() != 3) return false;
  for (const auto& entry : table->list) {
    if (entry->ekey) return false;
    const JN* row = unparen(entry->b.get());
    if (!row || row->kind != JK::Table || row->list.size() != 2 || row->list[0]->ekey ||
        row->list[1]->ekey) {
      return false;
    }
  }
  if (!statement->a || statement->a->list.size() != 1) return false;
  const JN* body = statement->a->list[0].get();
  if (!body || body->kind != JK::While) return false;
  if (!body->b || body->b->list.size() != 1) return false;
  const JN* assignment = body->b->list[0].get();
  return assignment && assignment->kind == JK::Assignment && assignment->list.size() == 4 &&
         assignment->list2.size() == 4;
}

// flow.js ak: the three-metamethod proxy metatable.
bool proxy_metatable(const JN* node) {
  if (!node || node->kind != JK::Table || node->list.size() != 3) return false;
  for (const auto& entry : node->list) {
    const JN* key = entry->a.get();
    if (!key || key->kind != JK::String) return false;
    if (key->str != u"__add" && key->str != u"__sub" && key->str != u"__index" &&
        key->str != u"__mul" && key->str != u"__div" && key->str != u"__pow" &&
        key->str != u"__concat") {
      return false;
    }
  }
  return true;
}

struct ShapeStats {
  bool wrapper = false;
  bool rotate = false;
  bool proxy = false;
  bool dispatcher = false;
  bool an = false;      // the cipher modulus
  bool cn = false;      // the cipher prime
  bool dn = false;      // explicit numeric-for step
  bool stepless = false;
};

struct Tracker {
  S name;
  long ifs = 0;
  bool assigns = false;
  bool compares = false;
};

std::optional<Tracker> tracker_for(const JN* condition) {
  const JN* plain = unparen(condition);
  if (!plain || plain->kind != JK::Name) return std::nullopt;
  return Tracker{plain->str, 0, false, false};
}

constexpr double kCipherModulus = 35184372088832.0;
constexpr double kCipherPrime = 257.0;

bool compare_op(const S& op) {
  return op == u"<" || op == u">" || op == u"<=" || op == u">=";
}

void survey_shapes_enter(JN& node, std::vector<std::optional<Tracker>>& stack, ShapeStats& out) {
  switch (node.kind) {
    case JK::While:
      stack.push_back(tracker_for(node.a.get()));
      return;
    case JK::If:
      for (auto& tracker : stack) {
        if (tracker) tracker->ifs += 1;
      }
      return;
    case JK::Assignment:
      for (auto& tracker : stack) {
        if (!tracker || tracker->assigns) continue;
        for (const auto& target : node.list) {
          const JN* plain = unparen(target.get());
          if (plain && plain->kind == JK::Name && plain->str == tracker->name) {
            tracker->assigns = true;
            break;
          }
        }
      }
      return;
    case JK::Binary:
      if (!compare_op(node.str)) return;
      for (auto& tracker : stack) {
        if (!tracker || tracker->compares) continue;
        const JN* lhs = unparen(node.a.get());
        const JN* rhs = unparen(node.b.get());
        const bool lhs_match = lhs && lhs->kind == JK::Name && lhs->str == tracker->name;
        const bool rhs_match = rhs && rhs->kind == JK::Name && rhs->str == tracker->name;
        if (lhs_match || rhs_match) tracker->compares = true;
      }
      return;
    case JK::Return:
      if (!out.wrapper && vararg_wrapper(&node)) out.wrapper = true;
      return;
    case JK::Number:
      if (node.num == kCipherModulus) out.an = true;
      else if (node.num == kCipherPrime) out.cn = true;
      return;
    case JK::Table:
      if (!out.proxy && proxy_metatable(&node)) out.proxy = true;
      return;
    case JK::GenericFor:
      if (!out.rotate && rotation_loop(&node)) out.rotate = true;
      return;
    case JK::NumericFor:
      if (node.c) {
        const JN* step = unparen(node.c.get());
        if (step && step->kind == JK::Number && step->num == 1) out.dn = true;
      } else {
        out.stepless = true;
      }
      return;
    default:
      return;
  }
}

void survey_shapes(JN& root, ShapeStats& out) {
  std::vector<std::optional<Tracker>> stack;
  std::function<void(JN&)> visit = [&](JN& node) {
    survey_shapes_enter(node, stack, out);
    js::for_each_child(node, [&](NP& child) { visit(*child); });
    if (node.kind == JK::While) {
      std::optional<Tracker> tracker = stack.back();
      stack.pop_back();
      if (tracker && tracker->ifs >= 2 && tracker->assigns && tracker->compares) {
        out.dispatcher = true;
      }
    }
  };
  visit(root);
}

// ---- flow.js at/au/report: the weighted evidence ----------------------------------------------

std::vector<Evidence> evidence_for(const Scan& scan, const NameStats& names,
                                   const ShapeStats& shapes) {
  std::vector<Evidence> out;
  auto add = [&](long weight, S label) {
    out.push_back({weight, std::string(label.begin(), label.end())});
  };
  if (shapes.dispatcher) add(2, u"a register machine dispatch loop");
  if (shapes.an && shapes.cn) add(2, u"the string cipher's 2^45 modulus and 257 prime");
  if (shapes.rotate) add(2, u"the constant table's rotation loop");
  if (scan.counts.un > 0) {
    add(2, u16(scan.counts.un) + u" string(s) carrying numeric escapes for printable text");
  }
  if (scan.counts.Fe > 0) {
    add(scan.counts.Fe > 1 ? 2 : 1,
        u16(scan.counts.Fe) + u" hexadecimal number(s) in mixed case");
  }
  if (shapes.wrapper) add(1, u"the vararg wrapper around the whole program");
  if (scan.counts.qe > 0) {
    add(1, u16(scan.counts.qe) + u" table(s) separated by both ',' and ';'");
  } else if (scan.counts.ln > 0) {
    add(1, u16(scan.counts.ln) + u" table entries separated by ';'");
  }
  if (shapes.proxy) add(1, u"a three metamethod proxy metatable");
  if (shapes.dn) add(1, u"a numeric for loop with its default step written out");
  if (names.breadth >= 12) {
    add(1, u16(names.breadth) + u" distinct single letter local names");
  }
  if (names.shadowed > 0) {
    add(1, u16(names.shadowed) + u" local name(s) shadowing a name already in scope");
  }
  if (names.declared >= 2 && names.short_ == names.declared && names.kt == names.declared) {
    add(1, u16(names.declared) + u" local names, all one or two letters");
  }
  return out;
}

long required_weight(long tokens) {
  return tokens >= 2000 ? 4 : tokens >= 300 ? 2 : 1;
}

Report make_report(const Scan& scan, JN* chunk) {
  Report out;
  const NameStats names = chunk ? name_stats(*chunk) : NameStats{};
  ShapeStats shapes;
  if (chunk) survey_shapes(*chunk, shapes);
  out.evidence = evidence_for(scan, names, shapes);
  long weight = 0;
  for (const Evidence& item : out.evidence) weight += item.weight;
  out.weight = weight;
  out.required = required_weight(scan.counts.tokens);
  out.reasons = scan.violations;
  if (out.reasons.empty() && shapes.stepless) out.reasons.push_back("for loop without step");
  if (out.reasons.empty() && weight < out.required) {
    std::string message = "insufficient Prometheus signatures";
    if (!out.evidence.empty()) {
      message += " (";
      for (std::size_t i = 0; i < out.evidence.size(); ++i) {
        if (i) message += ", ";
        message += out.evidence[i].label;
      }
      message += ")";
    }
    out.reasons.push_back(message);
  }
  out.prometheus = out.reasons.empty();
  return out;
}

// ---- flow.js bl: the fast path ----------------------------------------------------------------

std::basic_regex<char16_t> compile(const char* pattern) {
  return std::basic_regex<char16_t>(S(pattern, pattern + std::strlen(pattern)),
                                    std::regex::ECMAScript);
}

bool has(const S& source, const char* ascii) {
  const S needle(ascii, ascii + std::strlen(ascii));
  return source.find(needle) != S::npos;
}

}  // namespace

bool fast_path(std::u16string_view source) {
  const S text(source);
  static const std::basic_regex<char16_t> creator = compile(
      "local\\s+function\\s+[A-Za-z_]\\w*\\s*\\([^)]*\\)\\s*local\\s+\\w+\\s*=\\s*\\{\\s*\\}");
  static const std::basic_regex<char16_t> opcode_slot = compile("\\[[ ]*4[ ]*\\]");
  static const std::basic_regex<char16_t> return_function = compile("return\\s*\\(\\s*function");
  static const std::basic_regex<char16_t> metamethod_table = compile(
      "local\\s+\\w+\\s*=\\s*\\{[^\\n]{0,240}__len[^\\n]{0,240}__index");
  const bool b = std::regex_search(text, creator) && has(text, "unknown VM opcode") &&
                 std::regex_search(text, opcode_slot);
  const bool c = has(text, "getfenv") && has(text, "setfenv") && has(text, "newproxy") &&
                 has(text, "tonumber") && has(text, "ipairs") &&
                 std::regex_search(text, return_function);
  const bool d = has(text, "getfenv") && has(text, "setfenv") &&
                 std::regex_search(text, return_function) &&
                 std::regex_search(text, metamethod_table);
  return b || c || d;
}

namespace {

// flow.js String.prototype.trim (the ASCII subset Lua sources use).
S trim_source(std::u16string_view source) {
  std::size_t begin = 0;
  std::size_t end = source.size();
  auto space = [](char16_t c) {
    return c == u' ' || c == u'\t' || c == u'\n' || c == u'\r' || c == u'\f' || c == u'\v' ||
           c == 0x00a0 || c == 0xfeff;
  };
  while (begin < end && space(source[begin])) ++begin;
  while (end > begin && space(source[end - 1])) --end;
  return S(source.substr(begin, end - begin));
}

}  // namespace

Report identify(std::u16string_view source, js::JN* chunk) {
  return make_report(scan_source(trim_source(source)), chunk);
}

bool matches(std::u16string_view source, const std::function<js::JN&()>& get_chunk) {
  if (fast_path(source)) return true;
  const Scan scan = scan_source(trim_source(source));
  if (!scan.violations.empty()) return false;
  js::JN& chunk = get_chunk();
  return make_report(scan, &chunk).prometheus;
}

}  // namespace identify
}  // namespace prometheus
