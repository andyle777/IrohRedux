// Battery for the C++ port of src/analyze.js (port run 6, slice 1).
//
// Every case in test_analyze_cases.h was produced by the JS oracle
// (dist/iroh-node.js): the trace events and analyze options as JSON,
// and the oracle's full analysis document as JSON. The port must
// reproduce the document exactly — findings, scorecard, summary and
// neuron — byte for byte after serialization. The cases mirror
// tests/analyze.test.js: every finding code with a trace that fires
// it and one that does not, the scorecard's source/no-source pair,
// the unclosed-frames notes, and the F4 per-tracer coverage
// denominators on hand-built event lists.
//
// Build & run:  g++ -std=c++17 -Wall -Wextra test_analyze.cpp -o test_analyze && ./test_analyze
// (or `make test` in this directory). Run from cpp/: the repo root
// (for the acorn helper's node_modules) is the parent directory.

#include <cstdio>
#include <filesystem>
#include <string>

#include "iroh_analyze.hpp"
#include "test_analyze_cases.h"

using namespace iroh;

static int g_checks = 0;
static int g_failures = 0;

static void checkStrEq(const std::string& actual, const std::string& expected,
                       const char* what, const char* name) {
  g_checks += 1;
  if (actual == expected) return;
  g_failures += 1;
  size_t i = 0;
  while (i < actual.size() && i < expected.size() && actual[i] == expected[i]) ++i;
  std::fprintf(stderr, "FAIL %s (%s): first difference at byte %zu\n", name, what, i);
  std::fprintf(stderr, "  expected: ...%s\n", expected.substr(i > 60 ? i - 60 : 0, 160).c_str());
  std::fprintf(stderr, "  actual:   ...%s\n", actual.substr(i > 60 ? i - 60 : 0, 160).c_str());
}

int main() {
  std::error_code ec;
  std::filesystem::path rootPath = std::filesystem::canonical("..", ec);
  if (ec) {
    std::fprintf(stderr, "cannot locate the repo root from the cwd\n");
    return 1;
  }
  AnalyzePortOptions port;
  port.repoRoot = rootPath.string();

  int cases = 0;
  for (const AnalyzeCase& c : kAnalyzeCases) {
    cases += 1;
    Json events = detail::JsonParser(c.events).parse();
    Json options = detail::JsonParser(c.options).parse();
    Json analysis = analyze(events, options, port);
    checkStrEq(analyzeJsonStringify(analysis), c.expected, "analysis", c.name);
  }
  std::printf("test_analyze: %d cases, %d checks, %d failures\n", cases, g_checks, g_failures);
  if (g_failures == 0) {
    std::printf("test_analyze: all checks passed\n");
    return 0;
  }
  return 1;
}
