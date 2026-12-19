// Behavioural tests for the C++ port of the translator's
// JavaScript -> C++ leg (iroh_translate_js.hpp), drawn from the
// JavaScript suite (tests/translate.test.js):
//
//   - Every checkBothWays program's C++ half, the cross-call
//     type-consistency tests (conflicting argument types refused,
//     consistent calls accepted with the "verified consistent"
//     assumption, conflicting return types refused), the
//     uncalled-function cases (no type without a hint; the
//     options.types hint supplies it), the <cmath>-exactly-once
//     case, the process.exit cases (std::exit, and trace
//     evidence kept across the exit), the A10 C++-leg cases and
//     the unsupported for-in / class cases.
//   - For every case the port's emitted C++ must match the JS
//     implementation's emitted text exactly and the full report
//     (clean / assumptions / unsupported / notes / verify) must
//     match the oracle's. Where the suite runs the translation,
//     the emitted C++ compiles under g++ -std=c++17 and its
//     stdout must equal the original JS program's stdout.
//
// Expected texts and reports were generated from the JS
// implementation (see test_translate_jscpp_cases.h), never
// hand-derived.
//
// Build & run:  g++ -std=c++17 -Wall -Wextra test_translate_jscpp.cpp -o test_translate_jscpp && ./test_translate_jscpp
// (or `make test` in this directory).

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "iroh_translate_js.hpp"
#include "test_translate_jscpp_cases.h"

using iroh::translate::JsOptions;
using iroh::translate::Result;
using iroh::translate::translate_js_to_cpp;

static int g_failures = 0;
static std::string g_root;

#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                                     \
    }                                                                   \
  } while (0)

static void checkStrEq(const std::string& actual, const std::string& expected,
                       const char* what, int line) {
  if (actual != expected) {
    std::fprintf(stderr, "FAIL line %d: %s\n  expected: %s\n  actual:   %s\n",
                 line, what, expected.c_str(), actual.c_str());
    ++g_failures;
  }
}
#define CHECK_STR(actual, expected, what) \
  checkStrEq((actual), (expected), (what), __LINE__)

static std::string g_tmpdir;

static std::string writeTemp(const std::string& name,
                             const std::string& content) {
  std::string path = g_tmpdir + "/" + name;
  std::ofstream f(path, std::ios::binary);
  f << content;
  f.close();
  return path;
}

struct ProcOut {
  int exitCode;
  std::string out;
  std::string err;
};

static ProcOut runArgv(const std::vector<std::string>& argv,
                       const std::string& input) {
  iroh::translate::detail::JsCapture r =
      iroh::translate::detail::runCaptureTimeout(argv, input, 60000);
  ProcOut p;
  p.exitCode = r.spawnFailed ? -1 : (r.exited ? r.exitCode : -2);
  p.out = r.out;
  p.err = r.err;
  return p;
}

// The suite's runCpp: g++ -std=c++17, then run the binary.
static ProcOut runCpp(const std::string& code, bool& compiled) {
  std::string file = writeTemp("prog.cpp", code);
  std::string bin = g_tmpdir + "/prog";
  ProcOut c = runArgv({"g++", "-std=c++17", "-o", bin, file}, "");
  compiled = c.exitCode == 0;
  if (!compiled) return c;
  return runArgv({bin}, "");
}

static std::vector<std::string> cleanVec(const Result& r) {
  std::vector<std::string> out;
  for (const auto& c : r.report.clean) {
    out.push_back(c.construct + "|" + std::to_string(c.count) + "|" + c.detail);
  }
  return out;
}

static std::vector<std::string> assumptionVec(const Result& r) {
  std::vector<std::string> out;
  for (const auto& a : r.report.assumptions) {
    out.push_back(a.what + "|" + a.evidence);
  }
  return out;
}

static std::vector<std::string> unsVec(const Result& r) {
  std::vector<std::string> out;
  for (const auto& u : r.report.unsupported) {
    out.push_back(u.construct + "|" + u.message);
  }
  return out;
}

static void checkVecEq(const std::vector<std::string>& actual,
                       const std::vector<const char*>& expected,
                       const std::string& what) {
  if (actual.size() != expected.size()) {
    std::fprintf(stderr, "FAIL: %s: size %zu != expected %zu\n", what.c_str(),
                 actual.size(), expected.size());
    ++g_failures;
    return;
  }
  for (size_t i = 0; i < actual.size(); ++i) {
    if (actual[i] != expected[i]) {
      std::fprintf(stderr, "FAIL: %s[%zu]\n  expected: %s\n  actual:   %s\n",
                   what.c_str(), i, expected[i], actual[i].c_str());
      ++g_failures;
    }
  }
}

int main() {
  char* tmp = std::getenv("TMPDIR");
  g_tmpdir = std::string(tmp ? tmp : "/tmp") + "/iroh-translate-jscpp-test";
  std::filesystem::create_directories(g_tmpdir);
  std::error_code ec;
  std::filesystem::path rootPath = std::filesystem::canonical("..", ec);
  if (ec) {
    std::fprintf(stderr, "cannot locate the repo root from the cwd\n");
    return 1;
  }
  g_root = rootPath.string();

  for (const JsCppCaseExpect& c : kJsCppCases) {
    JsOptions options;
    options.repoRoot = g_root;
    if (c.options == 3) {
      options.hasTypes = true;
      iroh::translate::FuncHint hint;
      hint.hasParams = true;
      hint.params = {"int", "int"};
      hint.hasReturns = true;
      hint.returns = "int";
      options.types.functions["add"] = hint;
    }
    Result r = translate_js_to_cpp(c.src, options);
    std::string what = std::string("case ") + c.name;
    CHECK_STR(r.code, c.code, (what + " code").c_str());
    CHECK(r.report.ok == c.ok);
    CHECK(r.report.from == "javascript");
    CHECK(r.report.to == "cpp");
    CHECK(r.report.staticOnly == false);
    checkVecEq(cleanVec(r), c.clean, what + " clean");
    checkVecEq(assumptionVec(r), c.assumptions, what + " assumptions");
    checkVecEq(unsVec(r), c.unsupported, what + " unsupported");
    checkVecEq(r.report.notes, c.notes, what + " notes");
    CHECK(r.report.hasVerify);
    const iroh::translate::Verify& v = r.report.verify;
    CHECK(v.attempted == (c.vAttempted != 0));
    int ran = !v.hasRun ? -1 : (v.ran ? 1 : 0);
    CHECK(ran == c.vRan);
    if (c.vReason == nullptr) {
      CHECK(!v.hasReason);
    } else {
      CHECK(v.hasReason);
      CHECK_STR(v.reason, c.vReason, (what + " verify reason").c_str());
    }
    CHECK(v.hasInterpreter == (c.vInterpreter >= 0));
    CHECK(v.hasExit == c.vHasExit);
    CHECK(!v.hasStderr);
    if (c.runStdout != nullptr) {
      bool compiled = false;
      ProcOut run = runCpp(r.code, compiled);
      CHECK(compiled);
      CHECK(run.exitCode == 0);
      CHECK_STR(run.out, c.runStdout, (what + " cpp stdout").c_str());
    }
  }

  if (g_failures == 0) {
    std::printf("test_translate_jscpp: all translator checks passed\n");
    return 0;
  }
  std::fprintf(stderr, "test_translate_jscpp: %d failure(s)\n", g_failures);
  return 1;
}
