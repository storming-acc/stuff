#include "parser.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

namespace prometheus {
ParseError::ParseError(std::string message, std::size_t at, unsigned row, unsigned col)
    : std::runtime_error(std::move(message)), offset(at), line(row), column(col) {}

namespace {
class Parser {
 public:
  explicit Parser(std::u16string_view source) : source_(source), tokens_(lex(source)) {
    for (const auto& t : tokens_) {
      if (t.terminated) continue;
      unsigned line = 1, col = 1;
      for (std::size_t i = 0; i < t.begin; ++i) {
        if (source_[i] == u'\n') { ++line; col = 1; }
        else if (source_[i] == u'\r') { if (i + 1 == t.begin || source_[i + 1] != u'\n') { ++line; col = 1; } }
        else ++col;
      }
      throw ParseError("unterminated string or comment", t.begin, line, col);
    }
    tokens_.erase(std::remove_if(tokens_.begin(), tokens_.end(), [](const Token& t) {
      return t.kind == TokenKind::comment;
    }), tokens_.end());
  }
  ParseResult run() {
    auto root = node(NodeKind::chunk, 0);
    root->children.push_back(block({}));
    if (!done()) fail("unexpected token");
    root->end = source_.size();
    return {std::move(root), std::move(tokens_)};
  }
 private:
  std::u16string_view source_;
  std::vector<Token> tokens_;
  std::size_t at_ = 0;
  const Token* token(std::size_t n = 0) const { return at_ + n < tokens_.size() ? &tokens_[at_ + n] : nullptr; }
  std::u16string_view value(const Token& t) const { return source_.substr(t.begin, t.end - t.begin); }
  std::u16string_view text(std::size_t n = 0) const { auto t = token(n); return t ? value(*t) : std::u16string_view{}; }
  bool done() const { return at_ == tokens_.size(); }
  bool is(std::u16string_view s) const { return text() == s; }
  bool take(std::u16string_view s) { if (!is(s)) return false; ++at_; return true; }
  [[noreturn]] void fail(const char* message) const {
    const std::size_t pos = token() ? token()->begin : source_.size();
    unsigned line = 1, col = 1;
    for (std::size_t i = 0; i < pos; ++i) {
      if (source_[i] == u'\n') { ++line; col = 1; }
      else if (source_[i] == u'\r') { if (i + 1 == pos || source_[i + 1] != u'\n') { ++line; col = 1; } }
      else ++col;
    }
    throw ParseError(message, pos, line, col);
  }
  std::unique_ptr<Node> node(NodeKind kind, std::size_t begin) const {
    auto n = std::make_unique<Node>(); n->kind = kind; n->begin = begin; n->end = begin; return n;
  }
  std::unique_ptr<Node> leaf(NodeKind kind) {
    if (!token()) fail("expected expression");
    auto t = *token(); ++at_;
    auto n = node(kind, t.begin); n->end = t.end; n->text.assign(value(t)); return n;
  }
  const Token& expect(std::u16string_view s) {
    if (!is(s)) fail("unexpected token");
    return tokens_[at_++];
  }
  std::unique_ptr<Node> block(std::initializer_list<std::u16string_view> stop) {
    const std::size_t start = token() ? token()->begin : source_.size();
    auto b = node(NodeKind::block, start);
    while (!done()) {
      // Empty statements (`;`) are allowed before any statement, as in the JavaScript parser.
      while (take(u";")) {}
      if (done()) break;
      bool end = false; for (auto s : stop) if (is(s)) end = true;
      if (end) break;
      const auto before = at_;
      b->children.push_back(statement());
      take(u";");
      if (before == at_) fail("parser made no progress");
      // `return` must be the last statement of its block (JavaScript parser rule).
      if (b->children.back()->kind == NodeKind::return_stmt && !done()) {
        bool stop_here = false; for (auto s : stop) if (is(s)) stop_here = true;
        if (!stop_here) fail("unexpected token after return");
      }
    }
    b->end = at_ ? tokens_[at_ - 1].end : start;
    return b;
  }
  std::unique_ptr<Node> statement() {
    if (is(u"export") || is(u"type")) {
      const auto start = token()->begin;
      take(u"export");
      if (!take(u"type")) fail("expected type after export");
      auto n = node(NodeKind::type_decl, start);
      n->children.push_back(name());
      if (take(u"<")) {
        int depth = 1;
        while (!done() && depth) {
          if (take(u"<")) ++depth;
          else if (take(u">")) --depth;
          else ++at_;
        }
        if (depth) fail("unterminated type parameters");
      }
      expect(u"=");
      skip_type_line();
      n->end = at_ ? tokens_[at_ - 1].end : start;
      return n;
    }
    if (take(u"local")) {
      const auto start = tokens_[at_ - 1].begin;
      if (take(u"function")) {
        auto n = node(NodeKind::local_function, start);
        n->children.push_back(name());
        n->arity = 1;
        n->children.push_back(function_body());
        n->end = n->children.back()->end;
        return n;
      }
      auto n = node(NodeKind::local_decl, start);
      do {
        n->children.push_back(name());
        if (take(u":")) skip_type({u",", u"="});
      } while (take(u","));
      n->arity = n->children.size();
      if (take(u"=")) { do { n->children.push_back(expression()); } while (take(u",")); }
      n->end = n->children.back()->end; return n;
    }
    if (take(u"function")) {
      auto n = node(NodeKind::function_decl, tokens_[at_ - 1].begin);
      n->children.push_back(name());
      while (is(u".") || is(u":")) {
        n->text.push_back(text() == u":" ? u':' : u'.');
        ++at_;
        n->children.push_back(name());
      }
      n->children.push_back(function_body()); n->end = n->children.back()->end; return n;
    }
    if (take(u"return")) {
      auto n = node(NodeKind::return_stmt, tokens_[at_ - 1].begin);
      if (!done() && !is(u"end") && !is(u"else") && !is(u"elseif") && !is(u"until") && !is(u";") ) {
        do { n->children.push_back(expression()); } while (take(u","));
      }
      n->end = n->children.empty() ? tokens_[at_ - 1].end : n->children.back()->end; return n;
    }
    if (take(u"break")) return leaf_after(NodeKind::break_stmt);
    if (take(u"continue")) return leaf_after(NodeKind::continue_stmt);
    if (take(u"do")) {
      auto n = node(NodeKind::do_stmt, tokens_[at_ - 1].begin); n->children.push_back(block({u"end"}));
      n->end = expect(u"end").end; return n;
    }
    if (take(u"while")) {
      auto n = node(NodeKind::while_stmt, tokens_[at_ - 1].begin); n->children.push_back(expression()); expect(u"do");
      n->children.push_back(block({u"end"})); n->end = expect(u"end").end; return n;
    }
    if (take(u"repeat")) {
      auto n = node(NodeKind::repeat_stmt, tokens_[at_ - 1].begin); n->children.push_back(block({u"until"})); expect(u"until");
      n->children.push_back(expression()); n->end = n->children.back()->end; return n;
    }
    if (take(u"if")) {
      auto n = node(NodeKind::if_stmt, tokens_[at_ - 1].begin);
      n->children.push_back(expression()); expect(u"then"); n->children.push_back(block({u"elseif", u"else", u"end"}));
      n->arity = 1;
      while (take(u"elseif")) { n->children.push_back(expression()); expect(u"then"); n->children.push_back(block({u"elseif", u"else", u"end"})); ++n->arity; }
      if (take(u"else")) n->children.push_back(block({u"end"}));
      n->end = expect(u"end").end; return n;
    }
    if (take(u"for")) {
      const auto start = tokens_[at_ - 1].begin;
      auto first = name();
      if (take(u"=")) {
        auto n = node(NodeKind::numeric_for, start); n->children.push_back(std::move(first));
        n->arity = 1;
        n->children.push_back(expression()); expect(u","); n->children.push_back(expression());
        if (take(u",")) n->children.push_back(expression());
        expect(u"do");
        n->children.push_back(block({u"end"})); n->end = expect(u"end").end; return n;
      }
      auto n = node(NodeKind::generic_for, start); n->children.push_back(std::move(first));
      while (take(u",")) n->children.push_back(name());
      n->arity = n->children.size();
      expect(u"in");
      do { n->children.push_back(expression()); } while (take(u","));
      expect(u"do"); n->children.push_back(block({u"end"})); n->end = expect(u"end").end; return n;
    }
    auto first = expression();
    if (is(u"=") || is(u",") || is(u"+=") || is(u"-=") || is(u"*=") || is(u"/=") || is(u"%=") || is(u"^=") || is(u"..=")) {
      auto n = node(NodeKind::assignment, first->begin); n->children.push_back(std::move(first));
      while (take(u",")) n->children.push_back(expression());
      n->arity = n->children.size();
      if (done()) fail("expected assignment operator");
      auto op = leaf(NodeKind::binary); n->text = op->text;
      do { n->children.push_back(expression()); } while (take(u",")); n->end = n->children.back()->end; return n;
    }
    if (first->kind != NodeKind::call && first->kind != NodeKind::method_call) fail("expected assignment or function call");
    auto n = node(NodeKind::call_stmt, first->begin); n->end = first->end; n->children.push_back(std::move(first)); return n;
  }
  std::unique_ptr<Node> leaf_after(NodeKind kind) {
    auto n = node(kind, tokens_[at_ - 1].begin); n->end = tokens_[at_ - 1].end; return n;
  }
  static bool reserved_word(std::u16string_view word) {
    static const char16_t* const words[] = {
        u"and", u"break", u"do", u"else", u"elseif", u"end", u"false", u"for", u"function", u"goto",
        u"if", u"in", u"local", u"nil", u"not", u"or", u"repeat", u"return", u"then", u"true",
        u"until", u"while", u"continue"};
    for (auto w : words) if (word == w) return true;
    return false;
  }
  std::unique_ptr<Node> name() {
    if (!token() || token()->kind != TokenKind::identifier || reserved_word(value(*token()))) fail("expected name");
    return leaf(NodeKind::name);
  }
  void skip_type(std::initializer_list<std::u16string_view> stops) {
    int depth = 0;
    while (!done()) {
      if (depth == 0) { bool stop = false; for (auto s : stops) if (is(s)) stop = true; if (stop) return; }
      if (is(u"{") || is(u"(") || is(u"<") || is(u"[")) ++depth;
      if (is(u"}") || is(u")") || is(u">") || is(u"]")) --depth;
      ++at_;
    }
  }
  void skip_type_line() {
    int depth = 0;
    std::size_t line_start = at_ ? tokens_[at_ - 1].begin : 0;
    while (!done()) {
      const auto current_line = tokens_[at_].begin;
      bool crossed_line = false;
      for (std::size_t p = line_start; p < current_line; ++p) {
        if (source_[p] == u'\n' || source_[p] == u'\r') { crossed_line = true; break; }
      }
      if (crossed_line && depth == 0) return;
      if (is(u"{") || is(u"(") || is(u"<") || is(u"[")) ++depth;
      else if (is(u"}") || is(u")") || is(u">") || is(u"]")) --depth;
      ++at_;
      line_start = current_line;
    }
  }
  std::unique_ptr<Node> function_body() {
    const auto begin = token() ? token()->begin : source_.size();
    expect(u"("); auto n = node(NodeKind::function_expr, begin);
    if (!is(u")")) {
      do {
        if (take(u"...")) { auto v = node(NodeKind::vararg, tokens_[at_ - 1].begin); v->end = tokens_[at_ - 1].end; n->children.push_back(std::move(v)); }
        else {
          n->children.push_back(name());
          if (take(u":")) skip_type({u",", u")"});
        }
      } while (take(u","));
    }
    n->arity = n->children.size();
    expect(u")");
    if (take(u":")) skip_type({u"return", u"local", u"end"});
    n->children.push_back(block({u"end"})); n->end = expect(u"end").end; return n;
  }
  static int precedence(std::u16string_view op) {
    if (op == u"or") return 1;
    if (op == u"and") return 2;
    if (op == u"<" || op == u">" || op == u"<=" || op == u">=" || op == u"~=" || op == u"==") return 3;
    if (op == u"|") return 4;
    if (op == u"~") return 5;
    if (op == u"&") return 6;
    if (op == u"<<" || op == u">>") return 7;
    if (op == u"..") return 8;
    if (op == u"+" || op == u"-") return 9;
    if (op == u"*" || op == u"/" || op == u"//" || op == u"%") return 10;
    if (op == u"^") return 12;
    return 0;
  }
  std::unique_ptr<Node> expression(int min = 1) {
    auto left = unary();
    for (;;) {
      const int p = precedence(text());
      if (p < min) break;
      auto op = *token(); ++at_;
      const int next = (value(op) == u".." || value(op) == u"^") ? p : p + 1;
      auto right = expression(next);
      auto n = node(NodeKind::binary, left->begin); n->text.assign(value(op)); n->end = right->end;
      n->children.push_back(std::move(left)); n->children.push_back(std::move(right)); left = std::move(n);
    }
    if (min == 1 && take(u"?")) { auto yes = expression(); expect(u":"); auto no = expression(); auto n = node(NodeKind::binary, left->begin); n->text = u"if"; n->end = no->end; n->children.push_back(std::move(left)); n->children.push_back(std::move(yes)); n->children.push_back(std::move(no)); left = std::move(n); }
    return left;
  }
  std::unique_ptr<Node> unary() {
    if (is(u"not") || is(u"#") || is(u"-") || is(u"~")) {
      auto op = *token();
      ++at_;
      // All unary operators bind more tightly than comparisons and concatenation
      // and less tightly than exponentiation (matches the JavaScript parser).
      auto arg = expression(11);
      auto n = node(NodeKind::unary, op.begin);
      n->text.assign(value(op));
      n->end = arg->end;
      n->children.push_back(std::move(arg));
      return n;
    }
    return suffix(primary());
  }
  std::unique_ptr<Node> primary() {
    if (!token()) fail("expected expression");
    if (is(u"nil")) return leaf(NodeKind::nil_literal);
    if (is(u"true") || is(u"false")) return leaf(NodeKind::bool_literal);
    if (is(u"...")) return leaf(NodeKind::vararg);
    if (token()->kind == TokenKind::number) return leaf(NodeKind::number);
    if (token()->kind == TokenKind::string_literal) return leaf(NodeKind::string_literal);
    if (take(u"if")) {
      auto n = node(NodeKind::if_expr, tokens_[at_ - 1].begin);
      do {
        n->children.push_back(expression());
        expect(u"then");
        n->children.push_back(expression());
      } while (take(u"elseif"));
      expect(u"else");
      n->children.push_back(expression());
      n->end = n->children.back()->end;
      return n;
    }
    if (take(u"function")) return function_body();
    if (take(u"(")) { auto n = node(NodeKind::paren, tokens_[at_ - 1].begin); n->children.push_back(expression()); n->end = expect(u")").end; return n; }
    if (take(u"{")) {
      auto n = node(NodeKind::table, tokens_[at_ - 1].begin);
      while (!done() && !is(u"}")) {
        if (take(u"[")) { auto key = expression(); expect(u"]"); expect(u"="); auto val = expression(); auto f = node(NodeKind::field,key->begin); f->children.push_back(std::move(key)); f->children.push_back(std::move(val)); f->end=f->children.back()->end; n->children.push_back(std::move(f)); }
        else if (token()->kind == TokenKind::identifier && !reserved_word(text()) && text(1) == u"=") { auto key=name(); expect(u"="); auto val=expression(); auto f=node(NodeKind::field,key->begin); f->text=u"named"; f->children.push_back(std::move(key)); f->children.push_back(std::move(val)); f->end=f->children.back()->end; n->children.push_back(std::move(f)); }
        else { auto f=node(NodeKind::array_field,token()->begin); f->children.push_back(expression()); f->end=f->children.back()->end; n->children.push_back(std::move(f)); }
        if (!take(u",") && !take(u";")) break;
      }
      n->end=expect(u"}").end; return n;
    }
    return name();
  }
  std::unique_ptr<Node> suffix(std::unique_ptr<Node> base) {
    for (;;) {
      if (take(u"::")) {
        const auto type_start = at_;
        int depth = 0;
        while (!done()) {
          const auto t = text();
          if (depth == 0 && (t == u"," || t == u")" || t == u"]" || t == u"}" || t == u";" ||
              t == u"+" || t == u"-" || t == u"*" || t == u"/" || t == u"//" || t == u"and" || t == u"or" ||
              t == u"then" || t == u"else" || t == u"elseif" || t == u"end" || t == u"do")) break;
          if (t == u"<" || t == u"{" || t == u"(" || t == u"[") ++depth;
          else if (t == u">" || t == u"}" || t == u")" || t == u"]") --depth;
          ++at_;
        }
        if (at_ == type_start) fail("expected type after cast operator");
        auto n = node(NodeKind::type_cast, base->begin);
        n->children.push_back(std::move(base));
        n->text.assign(source_.substr(tokens_[type_start].begin, tokens_[at_ - 1].end - tokens_[type_start].begin));
        n->end = tokens_[at_ - 1].end;
        base = std::move(n);
      }
      else if (take(u".")) { auto n=node(NodeKind::member,base->begin); n->children.push_back(std::move(base)); n->children.push_back(name()); n->end=n->children.back()->end; base=std::move(n); }
      else if (take(u"[")) { auto n=node(NodeKind::index,base->begin); n->children.push_back(std::move(base)); n->children.push_back(expression()); n->end=expect(u"]").end; base=std::move(n); }
      else if (take(u":")) { auto method=name(); auto n=node(NodeKind::method_call,base->begin); n->children.push_back(std::move(base)); n->children.push_back(std::move(method)); arguments(*n); base=std::move(n); }
      else if (is(u"(") || is(u"{") || (token() && token()->kind==TokenKind::string_literal)) { auto n=node(NodeKind::call,base->begin); n->children.push_back(std::move(base)); arguments(*n); base=std::move(n); }
      else break;
    }
    return base;
  }
  void arguments(Node& call) {
    if (take(u"(")) { if (!is(u")")) do { call.children.push_back(expression()); } while (take(u",")); call.end=expect(u")").end; }
    else if (is(u"{")) { call.children.push_back(primary()); call.end=call.children.back()->end; }
    else if (token() && token()->kind==TokenKind::string_literal) { call.children.push_back(leaf(NodeKind::string_literal)); call.end=call.children.back()->end; }
    else fail("expected call arguments");
  }
};
}  // namespace

ParseResult parse(std::u16string_view source) { return Parser(source).run(); }
}  // namespace prometheus
