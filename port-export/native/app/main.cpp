#include "../core/cfg.hpp"
#include "../core/dataflow.hpp"
#include "../core/interpreter.hpp"
#include "../core/optimizer.hpp"
#include "../core/format.hpp"
#include "../core/parser.hpp"
#include "../core/printer.hpp"
#include "../core/renamer.hpp"
#include "../core/bridge.hpp"
#include "../core/resolver.hpp"

#include <charconv>
#include <chrono>
#include <iomanip>
#include <sstream>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
std::u16string decode_utf8(const std::string& input) {
  std::u16string output;
  for (std::size_t i = 0; i < input.size();) {
    const auto first = static_cast<unsigned char>(input[i++]);
    std::uint32_t code = first;
    std::uint32_t minimum = 0;
    unsigned continuation = 0;
    if ((first & 0xe0) == 0xc0) { code = first & 0x1f; continuation = 1; minimum = 0x80; }
    else if ((first & 0xf0) == 0xe0) { code = first & 0x0f; continuation = 2; minimum = 0x800; }
    else if ((first & 0xf8) == 0xf0) { code = first & 0x07; continuation = 3; minimum = 0x10000; }
    else if (first >= 0x80) throw std::runtime_error("invalid UTF-8 input");
    for (unsigned n = 0; n < continuation; ++n) {
      if (i >= input.size()) throw std::runtime_error("truncated UTF-8 input");
      const auto next = static_cast<unsigned char>(input[i++]);
      if ((next & 0xc0) != 0x80) throw std::runtime_error("invalid UTF-8 continuation byte");
      code = (code << 6) | (next & 0x3f);
    }
    if (code < minimum || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)) throw std::runtime_error("invalid Unicode scalar value");
    if (code <= 0xffff) output.push_back(static_cast<char16_t>(code));
    else { code -= 0x10000; output.push_back(static_cast<char16_t>(0xd800 + (code >> 10))); output.push_back(static_cast<char16_t>(0xdc00 + (code & 0x3ff))); }
  }
  return output;
}
std::string encode_utf8(std::u16string_view input) {
  std::string output;
  for (std::size_t i = 0; i < input.size(); ++i) {
    std::uint32_t code = input[i];
    if (code >= 0xd800 && code <= 0xdbff && i + 1 < input.size() && input[i + 1] >= 0xdc00 && input[i + 1] <= 0xdfff) {
      code = 0x10000 + ((code - 0xd800) << 10) + (input[++i] - 0xdc00);
    } else if (code >= 0xd800 && code <= 0xdfff) code = 0xfffd;
    if (code <= 0x7f) output.push_back(static_cast<char>(code));
    else if (code <= 0x7ff) {
      output.push_back(static_cast<char>(0xc0 | (code >> 6)));
      output.push_back(static_cast<char>(0x80 | (code & 0x3f)));
    } else if (code <= 0xffff) {
      output.push_back(static_cast<char>(0xe0 | (code >> 12)));
      output.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
      output.push_back(static_cast<char>(0x80 | (code & 0x3f)));
    } else {
      output.push_back(static_cast<char>(0xf0 | (code >> 18)));
      output.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3f)));
      output.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
      output.push_back(static_cast<char>(0x80 | (code & 0x3f)));
    }
  }
  return output;
}
std::u16string runtime_string(const prometheus::RuntimeValue& value) {
  switch (value.kind) {
    case prometheus::RuntimeValue::Kind::nil: return u"nil";
    case prometheus::RuntimeValue::Kind::boolean: return value.boolean ? u"true" : u"false";
    case prometheus::RuntimeValue::Kind::number: {
      char buffer[64]; auto result = std::to_chars(buffer, buffer + sizeof(buffer), value.number, std::chars_format::general, 15);
      std::u16string out;
      if (result.ec == std::errc{}) for (auto p = buffer; p != result.ptr; ++p) out.push_back(static_cast<unsigned char>(*p));
      return out;
    }
    case prometheus::RuntimeValue::Kind::string: return value.string;
    case prometheus::RuntimeValue::Kind::table: return u"table";
    case prometheus::RuntimeValue::Kind::function: case prometheus::RuntimeValue::Kind::builtin: return u"function";
    default: return u"unknown";
  }
}
void help() {
  std::cout << "Native C++ Lua/Luau syntax tool (recovery engine is not yet ported)\n"
               "Usage: prometheus-native [options] [input.lua]\n"
               "Reads stdin when no input path is given.\n\n"
               "  --format       Parse and print canonical source\n"
               "  --optimize     Apply native constant folding and dead-branch passes\n"
               "  --rename       Rename supported generated local identifiers\n"
               "  --analyze      Print scope/CFG/data-flow counts to stderr\n"
               "  --run          Execute the supported Lua subset; print returned values\n"
               "  --check        Parse only; emit no source\n"
               "  --deobfuscate  Run the full recovery pipeline (alias: the bridge entry)\n"
               "  --ms           Prepend a timing comment to --deobfuscate output\n"
               "  -o, --output   Write result to a file\n"
               "  -h, --help     Show this help\n";
}
}

#include <execinfo.h>
#include <csignal>
#include <unistd.h>
static void sigalrm_backtrace(int) {
  void* frames[256];
  int n = backtrace(frames, 256);
  char** syms = backtrace_symbols(frames, n);
  fprintf(stderr, "[alarm] stack:\n");
  for (int i = 0; i < n; ++i) fprintf(stderr, "  %s\n", syms[i]);
  free(syms);
  _exit(3);
}

int main(int argc, char** argv) {
  signal(SIGALRM, sigalrm_backtrace);
  signal(SIGSEGV, sigalrm_backtrace);
  signal(SIGABRT, sigalrm_backtrace);
  alarm(300);
  bool format = false, optimize = false, rename = false, analyze = false, check = false, run = false;
  bool deobfuscate = false, show_ms = false;
  std::string input_path, output_path;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") { help(); return 0; }
    if (arg == "--format") { format = true; continue; }
    if (arg == "--optimize") { optimize = true; continue; }
    if (arg == "--rename") { rename = true; continue; }
    if (arg == "--analyze") { analyze = true; continue; }
    if (arg == "--run") { run = true; continue; }
    if (arg == "--check") { check = true; continue; }
    if (arg == "--deobfuscate") { deobfuscate = true; continue; }
    if (arg == "--ms") { show_ms = true; continue; }
    if (arg == "-o" || arg == "--output") {
      if (++i >= argc) { std::cerr << "missing output path\n"; return 2; }
      output_path = argv[i]; continue;
    }
    if (!arg.empty() && arg[0] == '-') { std::cerr << "unknown option: " << arg << "\n"; return 2; }
    if (!input_path.empty()) { std::cerr << "only one input file is supported\n"; return 2; }
    input_path = arg;
  }
  if (check && (format || optimize || rename || analyze || run || deobfuscate || !output_path.empty())) {
    std::cerr << "--check cannot be combined with source-output or analysis options\n";
    return 2;
  }
  if (deobfuscate && (format || optimize || analyze || run)) {
    std::cerr << "--deobfuscate cannot be combined with --format/--optimize/--analyze/--run\n";
    return 2;
  }
  if (show_ms && !deobfuscate) {
    std::cerr << "--ms requires --deobfuscate\n";
    return 2;
  }
  try {
    std::string bytes;
    if (input_path.empty()) bytes.assign(std::istreambuf_iterator<char>(std::cin), {});
    else {
      std::ifstream input(input_path, std::ios::binary);
      if (!input) { std::cerr << "cannot open input: " << input_path << "\n"; return 2; }
      bytes.assign(std::istreambuf_iterator<char>(input), {});
    }
    auto source = decode_utf8(bytes);
    if (deobfuscate) {
      const auto started = std::chrono::steady_clock::now();
      std::u16string output = prometheus::bridge::ask(source, rename);
      if (show_ms) {
        const double ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - started)
                              .count();
        std::ostringstream timing;
        timing << "-- Deobfuscation time: " << std::fixed << std::setprecision(2) << ms << " ms\n";
        std::u16string prefix;
        for (char c : timing.str()) prefix.push_back(static_cast<unsigned char>(c));
        if (output == u"\n") output = prefix;
        else output = prefix + output;
      }
      const auto encoded = encode_utf8(output);
      if (output_path.empty()) std::cout << encoded;
      else {
        std::ofstream file(output_path, std::ios::binary);
        if (!file) { std::cerr << "cannot open output: " << output_path << "\n"; return 2; }
        file.write(encoded.data(), static_cast<std::streamsize>(encoded.size()));
        if (!file) { std::cerr << "failed writing output: " << output_path << "\n"; return 2; }
      }
      return 0;
    }
    auto parsed = prometheus::parse(source);
    if (check) return 0;
    std::size_t renamed = 0;
    if (rename) {
      auto result = prometheus::rename_generated(source, *parsed.root);
      source = std::move(result.source);
      renamed = result.renamed_bindings;
      parsed = prometheus::parse(source);
    }
    prometheus::OptimizationStats stats;
    if (optimize) stats = prometheus::optimize(*parsed.root);
    if (analyze) {
      auto resolution = prometheus::resolve(*parsed.root);
      const auto cfg = prometheus::build_cfg(*parsed.root);
      const auto dataflow = prometheus::constant_propagation(cfg, resolution);
      std::size_t reachable = 0;
      for (bool value : dataflow.reachable) reachable += value;
      std::cerr << "bindings=" << resolution.bindings.size() << " globals=" << resolution.global_reads
                << "/" << resolution.global_writes << " blocks=" << cfg.blocks.size()
                << " reachable=" << reachable << " iterations=" << dataflow.iterations
                << " renamed=" << renamed << " folded=" << stats.folded_expressions
                << " branches=" << stats.removed_branches << " loops=" << stats.removed_loops << "\n";
    }
    std::u16string output;
    if (run) {
      const auto result = prometheus::execute(*parsed.root);
      output = u"returns:";
      for (const auto& value : result.returns) { output.push_back(u' '); output += runtime_string(value); }
      output.push_back(u'\n');
    } else if (format && !optimize && !rename) output = prometheus::unparse_js_tree(*parsed.root, source);
    else output = (format || optimize || rename) ? prometheus::print(*parsed.root, source) : source;
    const auto encoded = encode_utf8(output);
    if (output_path.empty()) std::cout << encoded;
    else {
      std::ofstream file(output_path, std::ios::binary);
      if (!file) { std::cerr << "cannot open output: " << output_path << "\n"; return 2; }
      file.write(encoded.data(), static_cast<std::streamsize>(encoded.size()));
      if (!file) { std::cerr << "failed writing output: " << output_path << "\n"; return 2; }
    }
  } catch (const prometheus::ParseError& error) {
    std::cerr << "syntax error at " << error.line << ':' << error.column << ": " << error.what() << "\n";
    return 1;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 2;
  }
  return 0;
}
