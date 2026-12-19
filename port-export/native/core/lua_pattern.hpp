#pragma once

// Port of src/flow.js module `s` (the Lua 5.1 pattern matcher used by string.find, match, gsub and
// gmatch): class Matcher (flow.js `r`) and find (flow.js `s`). The matcher works on bytes; the
// JavaScript works on UTF-16 code units, which agree for ASCII text (the gate uses ASCII only).
// Pattern errors throw evaluator::LuaError with the same message as flow.js.

#include <optional>
#include <string>
#include <vector>

namespace prometheus {
namespace lua_pattern {

// JavaScript String.prototype.slice(start, end) (negative ends count from the end); the matcher and the
// string functions use it where flow.js uses slice.
std::string js_slice(const std::string& s, long start, long end);

// A capture: the matched text, or a 1-based position for `()` captures.
struct Capture {
  bool is_position = false;
  long position = 0;
  std::string text;
};

class Matcher {
 public:
  Matcher(std::string source, std::string pattern);

  // flow.js match(s, p): the end of a match of pattern[p..] at source[s..], or -1.
  long match(long s, long p);
  // flow.js captures(s, e, whole): the captures of the last match (whole match when there are none).
  std::vector<Capture> captures(long s, long e, bool whole = true) const;

  int level = 0;

 private:
  std::string src_;
  std::string pat_;
  long se_[32] = {};
  long mark_[32] = {};
  int depth_ = 0;

  long slen() const { return static_cast<long>(src_.size()); }
  long plen() const { return static_cast<long>(pat_.size()); }
  int pc(long i) const { return i >= 0 && i < plen() ? static_cast<unsigned char>(pat_[i]) : -1; }
  int sc(long i) const { return i >= 0 && i < slen() ? static_cast<unsigned char>(src_[i]) : -1; }

  long pr(long s, long p);
  long class_end(long p);
  bool match_class_set(int ch, long p, long end);
  bool single_match(long s, long p, long end);
  long match_balance(long s, long p);
  long match_capture(long s, int digit);
  long max_expand(long s, long p, long end);
  long min_expand(long s, long p, long end);
  long start_capture(long s, long p, long what);
  long end_capture(long s, long p);
  long capture_to_close();
};

// flow.js find(source, pattern, init): the first match at or after init (0-based), or nullopt.
struct Found {
  long start = 0;
  long end = 0;
  int level = 0;  // number of captures in the pattern (0: captures holds only the whole match)
  std::vector<Capture> captures;
};
std::optional<Found> find(const std::string& source, const std::string& pattern, long init = 0);

}  // namespace lua_pattern
}  // namespace prometheus
