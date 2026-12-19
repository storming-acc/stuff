#include "js_number.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace prometheus {
namespace js_number {
namespace {

// Exact decimal expansions (glibc prints the exact digits for this many places).
std::string exact_fixed(double a) {
  char buffer[1500];
  std::snprintf(buffer, sizeof buffer, "%.1100f", a);
  return buffer;
}

std::string exact_exponential(double a) {
  char buffer[1500];
  std::snprintf(buffer, sizeof buffer, "%.1100e", a);
  return buffer;
}

// Adds one to a string of decimal digits; returns true when the carry adds a leading digit.
bool increment(std::string& digits) {
  for (std::size_t i = digits.size(); i-- > 0;) {
    if (digits[i] != '9') {
      digits[i] += 1;
      return false;
    }
    digits[i] = '0';
  }
  digits.insert(digits.begin(), '1');
  return true;
}

// The significant digits and decimal exponent of a finite positive double, rounded half up to
// `count` digits.
void significant(double a, std::size_t count, std::string& kept, int& exponent) {
  const std::string s = exact_exponential(a);
  const std::size_t e_at = s.find('e');
  const std::string mantissa = s.substr(0, 1) + s.substr(2, e_at - 2);
  exponent = std::atoi(s.c_str() + e_at + 1);
  kept = mantissa.substr(0, count);
  if (mantissa.size() > count && mantissa[count] >= '5') {
    if (increment(kept)) {
      kept.pop_back();
      exponent += 1;
    }
  }
}

std::string pad_two(int value) {
  std::string text = std::to_string(std::abs(value));
  if (text.size() < 2) text.insert(text.begin(), '0');
  return text;
}

// Removes trailing zeros after a decimal point, then a trailing point (flow.js j).
std::string strip_fraction_zeros(std::string s) {
  if (s.find('.') == std::string::npos) return s;
  while (!s.empty() && s.back() == '0') s.pop_back();
  if (!s.empty() && s.back() == '.') s.pop_back();
  return s;
}

}  // namespace

std::string to_fixed(double x, int digits) {
  const std::string sign = x < 0 ? "-" : "";
  const std::string s = exact_fixed(std::fabs(x));
  const std::size_t dot = s.find('.');
  const std::string fraction = s.substr(dot + 1);
  std::string kept = s.substr(0, dot) + fraction.substr(0, static_cast<std::size_t>(digits));
  if (fraction[static_cast<std::size_t>(digits)] >= '5') increment(kept);
  const std::size_t split = kept.size() - static_cast<std::size_t>(digits);
  std::string integer = kept.substr(0, split);
  const std::size_t lead = integer.find_first_not_of('0');
  integer = lead == std::string::npos ? "0" : integer.substr(lead);
  return sign + integer + (digits > 0 ? "." + kept.substr(split) : std::string());
}

std::string to_exponential(double x, int digits) {
  const std::string sign = x < 0 ? "-" : "";
  const double a = std::fabs(x);
  std::string kept;
  int exponent = 0;
  if (a == 0) {
    kept.assign(static_cast<std::size_t>(digits) + 1, '0');
  } else {
    significant(a, static_cast<std::size_t>(digits) + 1, kept, exponent);
  }
  std::string out = sign + kept.substr(0, 1);
  if (digits > 0) out += "." + kept.substr(1);
  return out + "e" + (exponent < 0 ? "-" : "+") + pad_two(exponent);
}

std::string to_precision(double x, int precision) {
  const std::string sign = x < 0 ? "-" : "";
  const double a = std::fabs(x);
  std::string kept;
  int e = 0;
  if (a == 0) {
    kept.assign(static_cast<std::size_t>(precision), '0');
  } else {
    significant(a, static_cast<std::size_t>(precision), kept, e);
  }
  if (e < -6 || e >= precision) {
    std::string out = sign + kept.substr(0, 1);
    if (precision > 1) out += "." + kept.substr(1);
    return out + "e" + (e < 0 ? "-" : "+") + std::to_string(std::abs(e));
  }
  if (e >= 0) {
    const std::string frac = kept.substr(static_cast<std::size_t>(e) + 1);
    return sign + kept.substr(0, static_cast<std::size_t>(e) + 1) + (frac.empty() ? "" : "." + frac);
  }
  return sign + "0." + std::string(static_cast<std::size_t>(-e - 1), '0') + kept;
}

std::string format_g(double x, int precision) {
  // C's %g treats a precision of 0 as 1 (the reference passes 0 to toPrecision and throws).
  if (precision < 1) precision = 1;
  if (std::isnan(x)) return "nan";
  if (x == std::numeric_limits<double>::infinity()) return "inf";
  if (x == -std::numeric_limits<double>::infinity()) return "-inf";
  if (x == 0) return std::signbit(x) ? "-0" : "0";
  const int c = static_cast<int>(std::floor(std::log10(std::fabs(x))));
  if (c < -4 || c >= precision) {
    const std::string d = strip_fraction_zeros(to_precision(x / std::pow(10.0, c), precision));
    return d + "e" + (c < 0 ? "-" : "+") + pad_two(c);
  }
  return strip_fraction_zeros(to_fixed(x, std::max(0, precision - 1 - c)));
}

std::string number_text(double x) {
  if (std::isfinite(x) && x == std::trunc(x) && std::fabs(x) < 1e15) {
    return integer_digits(std::fabs(x)).insert(0, x < 0 ? "-" : "");
  }
  return format_g(x, 14);
}

std::string integer_digits(double a) {
  char buffer[64];
  std::snprintf(buffer, sizeof buffer, "%.0f", a);
  return buffer;
}

}  // namespace js_number
}  // namespace prometheus
