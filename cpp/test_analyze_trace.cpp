// Battery for the C++ port of the tracer-driver wrappers in
// src/analyze.js (port run 7, slice 2): analyzeTrace,
// analyzeTraceAsync, analyzeModule.
//
// Every case in test_analyze_trace_cases.h was produced by the JS
// oracle (dist/iroh-node.js): the wrapper's full { events, result,
// analysis } document, serialized per part, plus what the traced
// program printed — captured by overriding process.stderr.write,
// exactly as tests/analyze.test.js captures it. The port must
// reproduce the parts exactly: the events and result from the
// trace helper, the analysis from the native analyze(), and the
// program's prints on the programOutput channel (where the JS
// wrappers' stderr redirect surfaces in this port). The cases
// mirror tests/analyze.test.js: the hot loop in one call,
// top-level await, both stdout-discipline tests (sync and async),
// the module, and the wrappers' options plumbing (a raised
// threshold and an explicit analyze source through the wrapper).
//
// Build & run:  g++ -std=c++17 -Wall -Wextra test_analyze_trace.cpp -o test_analyze_trace && ./test_analyze_trace
// (or `make test` in this directory). Run from cpp/: the repo root
// (for dist/iroh-node.js and node_modules) is the parent directory.
//
// One comparison is deliberately not byte-exact, mirroring the JS
// oracle's own discipline: for the two stdout cases the events are
// not compared byte for byte. A program that reads `process` (both
// printing programs do, via process.stdout.write) produces a
// MEMBER_EXPR event whose object field is a snapshot of the host
// process object — argv, pid, the loaded-module registry — which
// no two host processes ever share, so the stream cannot match
// between the oracle's process and the helper's. tests/
// analyze.test.js asserts only the result and the channel
// discipline for these cases, never the stream; the battery does
// the same, plus the suite's wrapper invariant
// (analysis.summary.events == events.length) and the full analysis
// document, which is stable because analyze() never reads that
// payload. Every other case compares all four parts exactly.

#include <cstdio>
#include <filesystem>
#include <string>

#include "iroh_analyze.hpp"
#include "test_analyze_trace_cases.h"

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

static void checkTrue(bool cond, const char* what, const char* name) {
  g_checks += 1;
  if (cond) return;
  g_failures += 1;
  std::fprintf(stderr, "FAIL %s (%s)\n", name, what);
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
  for (const AnalyzeTraceCase& c : kAnalyzeTraceCases) {
    cases += 1;
    Json options = detail::JsonParser(c.options).parse();
    AnalyzeTraceOutcome out;
    std::string mode = c.mode;
    if (mode == "trace") {
      out = analyzeTrace(c.code, options, port);
    } else if (mode == "traceAsync") {
      out = analyzeTraceAsync(c.code, options, port);
    } else {
      out = analyzeModule(c.code, options, port);
    }
    checkTrue(out.ok, "wrapper call succeeds", c.name);
    if (!out.ok) {
      std::fprintf(stderr, "  %s error: %s\n", c.name, out.error.c_str());
      continue;
    }
    if (c.exactEvents) {
      checkStrEq(analyzeJsonStringify(out.events), c.expectedEvents, "events", c.name);
    } else {
      // The stdout-discipline cases: the oracle's assertions (result
      // and programOutput below) plus the wrapper invariant.
      double summaryEvents = out.analysis["summary"]["events"].as_number();
      checkTrue(out.events.is_array() &&
                    summaryEvents == static_cast<double>(out.events.as_array().size()),
                "analysis.summary.events == events.length", c.name);
    }
    checkStrEq(analyzeJsonStringify(out.result), c.expectedResult, "result", c.name);
    checkStrEq(analyzeJsonStringify(out.analysis), c.expectedAnalysis, "analysis", c.name);
    checkStrEq(out.programOutput, c.expectedProgramOutput, "programOutput", c.name);
  }
  std::printf("test_analyze_trace: %d cases, %d checks, %d failures\n", cases, g_checks, g_failures);
  if (g_failures == 0) {
    std::printf("test_analyze_trace: all checks passed\n");
    return 0;
  }
  return 1;
}
