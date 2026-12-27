#pragma once

// JavaScript number formatting used by the Lua number text and string.format (flow.js module c:
// `j` = format_g, `k` = number_text) and the Number methods it calls. The reference bundle calls
// `toFixed`, `toExponential` and `toPrecision` through names that are not defined there (`Ln`, `mi`,
// `bi`), so the gate supplies those methods in memory (scripts/diff-strings.js). Rounding follows
// ECMAScript: the nearest decimal, ties away from zero (printf rounds ties to even, so the digits are
// rounded here from the exact decimal expansion).

#include <string>

namespace prometheus {
namespace js_number {

// Number.prototype.toFixed(digits) for |x| below 1e21.
std::string to_fixed(double x, int digits);
// Number.prototype.toExponential(digits), with the exponent padded to two digits (flow.js %e).
std::string to_exponential(double x, int digits);
// Number.prototype.toPrecision(precision) in fixed or exponential notation.
std::string to_precision(double x, int precision);
// flow.js j(a, precision): %g formatting, also used for numbers that are not integers.
std::string format_g(double x, int precision);
// flow.js k(a): String(a) for integers below 1e15, else format_g(a, 14).
std::string number_text(double x);
// Exact decimal digits of a non-negative integer-valued double.
std::string integer_digits(double a);

}  // namespace js_number
}  // namespace prometheus
