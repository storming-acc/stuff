#include "str_pass.hpp"

#include "decoder.hpp"

namespace prometheus {
namespace strpass {

PassReport run_pass(js::JN& chunk, const std::function<void()>& resolve) {
  PassReport report;
  resolve();
  long folded = 0;
  long strings = 0;
  decoder::Evaluator evaluator(chunk);
  evaluator.prepare([&](js::JN& statement, std::size_t) {
    const auto counts = evaluator.fold_statement(statement);
    folded += static_cast<long>(counts.folded);
    strings += static_cast<long>(counts.strings);
  });
  const auto swept = evaluator.fold_indexes(chunk);
  folded += static_cast<long>(swept.folded);
  strings += static_cast<long>(swept.strings);
  if (folded > 0) {
    report.notes.push_back({"resolved " + std::to_string(folded) + " hidden constant(s), " +
                                std::to_string(strings) + " string(s)",
                            folded});
    report.bumps.push_back({"decrypt.constants", folded});
    report.bumps.push_back({"decrypt.strings", strings});
  }
  if (!evaluator.skipped().empty()) {
    report.bumps.push_back({"decrypt.skippedStatements", static_cast<long>(evaluator.skipped().size())});
  }
  resolve();
  const std::size_t removed = evaluator.remove_prelude(chunk);
  if (removed > 0) {
    report.notes.push_back({"removed the " + std::to_string(removed) + "-statement decoder prelude",
                            static_cast<long>(removed)});
    report.bumps.push_back({"decrypt.preludeRemoved", static_cast<long>(removed)});
    resolve();
  }
  return report;
}

}  // namespace strpass
}  // namespace prometheus
