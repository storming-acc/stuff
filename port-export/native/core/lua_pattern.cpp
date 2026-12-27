#include "lua_pattern.hpp"

#include <algorithm>

#include "evaluator.hpp"

namespace prometheus {
namespace lua_pattern {
namespace {

constexpr int kEscape = '%';
constexpr int kMaxCaptures = 32;        // flow.js e (LUA_MAXCAPTURES)
constexpr long kUnfinished = -1;        // flow.js f (capunfinished)
constexpr long kPosition = -2;          // flow.js g (CAP_POSITION)

bool is_digit(int c) { return c >= 48 && c <= 57; }
bool is_alpha(int c) { return (c >= 65 && c <= 90) || (c >= 97 && c <= 122); }
bool is_lower(int c) { return c >= 97 && c <= 122; }
bool is_upper(int c) { return c >= 65 && c <= 90; }
bool is_space(int c) { return c == 32 || (c >= 9 && c <= 13); }
bool is_control(int c) { return c < 32 || c == 127; }
bool is_punct(int c) {
  return (c >= 33 && c <= 47) || (c >= 58 && c <= 64) || (c >= 91 && c <= 96) || (c >= 123 && c <= 126);
}
bool is_hex(int c) { return is_digit(c) || (c >= 97 && c <= 102) || (c >= 65 && c <= 70); }

// flow.js q(a, b): the class named by the letter `cls` (upper case negates); other letters match
// themselves.
bool match_class(int c, int cls) {
  bool result = false;
  switch (cls >= 65 && cls <= 90 ? cls + 32 : cls) {
    case 'a': result = is_alpha(c); break;
    case 'c': result = is_control(c); break;
    case 'd': result = is_digit(c); break;
    case 'l': result = is_lower(c); break;
    case 'p': result = is_punct(c); break;
    case 's': result = is_space(c); break;
    case 'u': result = is_upper(c); break;
    case 'w': result = is_alpha(c) || is_digit(c); break;
    case 'x': result = is_hex(c); break;
    case 'z': result = c == 0; break;
    default: return cls == c;
  }
  return is_upper(cls) ? !result : result;
}

// JavaScript String.prototype.substr(start, length) for non-negative starts.
std::string js_substr(const std::string& s, long start, long length) {
  const long n = static_cast<long>(s.size());
  if (start < 0) start = std::max(0L, n + start);
  if (start > n) start = n;
  if (length <= 0) return "";
  return s.substr(static_cast<std::size_t>(start), static_cast<std::size_t>(std::min(length, n - start)));
}

}  // namespace

// JavaScript String.prototype.slice(start, end) for an end that may be negative (counts from the end).
std::string js_slice(const std::string& s, long start, long end) {
  const long n = static_cast<long>(s.size());
  if (end < 0) end = std::max(0L, n + end);
  if (end > n) end = n;
  if (start < 0) start = std::max(0L, n + start);
  if (start > n) start = n;
  if (end <= start) return "";
  return s.substr(static_cast<std::size_t>(start), static_cast<std::size_t>(end - start));
}

Matcher::Matcher(std::string source, std::string pattern) : src_(std::move(source)), pat_(std::move(pattern)) {}

// flow.js error(a)
[[noreturn]] static void fail(const std::string& message) { throw evaluator::LuaError(message); }

// flow.js In(a): the index just past the single-character class at a.
long Matcher::class_end(long p) {
  int c = pc(p);
  p += 1;
  if (c == kEscape) {
    if (p >= plen()) fail("pattern ends with '%'");
    return p + 1;
  }
  if (c == '[') {
    if (pc(p) == '^') p += 1;
    do {
      if (p >= plen()) fail("missing ']' in pattern");
      const int ch = pc(p);
      p += 1;
      if (ch == kEscape) {
        if (p >= plen()) fail("pattern ends with '%'");
        p += 1;
      }
    } while (pc(p) != ']');
    return p + 1;
  }
  return p;
}

// flow.js De(a, b, c): whether byte `ch` is in the set [b..c) (b at '[', c at the closing ']').
bool Matcher::match_class_set(int ch, long p, long end) {
  bool negate = false;
  p += 1;
  if (pc(p) == '^') {
    negate = true;
    p += 1;
  }
  while (p < end) {
    if (pc(p) == kEscape) {
      p += 1;
      if (match_class(ch, pc(p))) return !negate;
      p += 1;
    } else if (pc(p + 1) == '-' && p + 2 < end) {
      if (pc(p) <= ch && ch <= pc(p + 2)) return !negate;
      p += 3;
    } else {
      if (pc(p) == ch) return !negate;
      p += 1;
    }
  }
  return negate;
}

// flow.js Pe(a, b, c)
bool Matcher::single_match(long s, long p, long end) {
  if (s >= slen()) return false;
  const int ch = sc(s);
  const int f = pc(p);
  if (f == '.') return true;
  if (f == kEscape) return match_class(ch, pc(p + 1));
  if (f == '[') return match_class_set(ch, p, end - 1);
  return f == ch;
}

// flow.js cr(a, b): %bxy balanced match.
long Matcher::match_balance(long s, long p) {
  if (p + 1 >= plen()) fail("missing '%b' arguments");
  if (sc(s) != pc(p)) return -1;
  const int open = pc(p);
  const int close = pc(p + 1);
  int depth = 1;
  for (long i = s + 1; i < slen(); ++i) {
    const int ch = sc(i);
    if (ch == close) {
      depth -= 1;
      if (depth == 0) return i + 1;
    } else if (ch == open) {
      depth += 1;
    }
  }
  return -1;
}

// flow.js gr(a, b): back-reference %1..%9.
long Matcher::match_capture(long s, int digit) {
  const long c = digit - 49;
  if (c < 0 || c >= level || mark_[c] == kUnfinished) fail("invalid capture index %" + std::to_string(c + 1));
  const long d = mark_[c];
  const std::string text = js_substr(src_, se_[c], d);
  return js_substr(src_, s, d) == text ? s + d : -1;
}

// flow.js On(a, b, c): greedy repetition.
long Matcher::max_expand(long s, long p, long end) {
  long count = 0;
  while (single_match(s + count, p, end)) count += 1;
  while (count >= 0) {
    const long r = match(s + count, end + 1);
    if (r != -1) return r;
    count -= 1;
  }
  return -1;
}

// flow.js fr(a, b, c): lazy repetition.
long Matcher::min_expand(long s, long p, long end) {
  for (;;) {
    const long r = match(s, end + 1);
    if (r != -1) return r;
    if (single_match(s, p, end)) {
      s += 1;
    } else {
      return -1;
    }
  }
}

// flow.js Tn(a, b, c)
long Matcher::start_capture(long s, long p, long what) {
  const int l = level;
  if (l >= kMaxCaptures) fail("too many captures");
  se_[l] = s;
  mark_[l] = what;
  level = l + 1;
  const long r = match(s, p);
  if (r == -1) level -= 1;
  return r;
}

// flow.js hr(): the innermost unfinished capture.
long Matcher::capture_to_close() {
  for (long l = level - 1; l >= 0; --l) {
    if (mark_[l] == kUnfinished) return l;
  }
  fail("invalid capture");
}

// flow.js dr(a, b)
long Matcher::end_capture(long s, long p) {
  const long l = capture_to_close();
  mark_[l] = s - se_[l];
  const long r = match(s, p);
  if (r == -1) mark_[l] = kUnfinished;
  return r;
}

// flow.js pr(a, b): the matching loop (tail-recursive forms are iterations).
long Matcher::pr(long s, long p) {
  for (;;) {
    if (p >= plen()) return s;
    switch (pc(p)) {
      case '(':
        return pc(p + 1) == ')' ? start_capture(s, p + 2, kPosition) : start_capture(s, p + 1, kUnfinished);
      case ')':
        return end_capture(s, p + 1);
      case '$':
        if (p + 1 == plen()) return s == slen() ? s : -1;
        break;
      case kEscape:
        switch (pc(p + 1)) {
          case 'b': {
            const long c = match_balance(s, p + 2);
            if (c == -1) return -1;
            s = c;
            p += 4;
            continue;
          }
          case 'f': {
            p += 2;
            if (pc(p) != '[') fail("expected '[' after '%f'");
            const long ep = class_end(p);
            const int prev = s == 0 ? 0 : sc(s - 1);
            const int cur = s < slen() ? sc(s) : 0;
            if (!match_class_set(prev, p, ep - 1) && match_class_set(cur, p, ep - 1)) {
              p = ep;
              continue;
            }
            return -1;
          }
          default:
            if (is_digit(pc(p + 1))) {
              const long d = match_capture(s, pc(p + 1));
              if (d == -1) return -1;
              s = d;
              p += 2;
              continue;
            }
            break;
        }
        break;
      default:
        break;
    }
    const long ep = class_end(p);
    const int suffix = ep < plen() ? pc(ep) : -1;
    const bool m = single_match(s, p, ep);
    if (suffix == '?') {
      if (m) {
        const long r = match(s + 1, ep + 1);
        if (r != -1) return r;
      }
      p = ep + 1;
      continue;
    }
    if (suffix == '+') return m ? max_expand(s + 1, p, ep) : -1;
    if (suffix == '*') return max_expand(s, p, ep);
    if (suffix == '-') return min_expand(s, p, ep);
    if (!m) return -1;
    s += 1;
    p = ep;
  }
}

// flow.js match(a, b): depth-limited entry to pr.
long Matcher::match(long s, long p) {
  depth_ += 1;
  struct Leave {
    int& depth;
    ~Leave() { depth -= 1; }
  } leave{depth_};
  if (depth_ > 220) fail("pattern too complex");
  return pr(s, p);
}

// flow.js captures(a, b, c)
std::vector<Capture> Matcher::captures(long s, long e, bool whole) const {
  if (level == 0 && whole) {
    Capture only;
    only.text = js_slice(src_, s, e);
    return {only};
  }
  std::vector<Capture> out;
  for (int l = 0; l < level; ++l) {
    Capture c;
    if (mark_[l] == kPosition) {
      c.is_position = true;
      c.position = se_[l] + 1;
    } else {
      c.text = js_substr(src_, se_[l], mark_[l]);
    }
    out.push_back(c);
  }
  return out;
}

// flow.js s(a, b, c)
std::optional<Found> find(const std::string& source, const std::string& pattern, long init) {
  const bool anchored = !pattern.empty() && pattern[0] == '^';
  const long start_at = anchored ? 1 : 0;
  long f = init;
  do {
    Matcher matcher(source, pattern);
    matcher.level = 0;
    const long r = matcher.match(f, start_at);
    if (r != -1) {
      Found found;
      found.start = f;
      found.end = r;
      found.level = matcher.level;
      found.captures = matcher.captures(f, r);
      return found;
    }
    f += 1;
  } while (f <= static_cast<long>(source.size()) && !anchored);
  return std::nullopt;
}

}  // namespace lua_pattern
}  // namespace prometheus
