// Behavioural tests for the C++ port of the translator's
// JavaScript -> Python leg (iroh_translate_js.hpp), drawn from
// the JavaScript suite (tests/translate.test.js):
//
//   - Every checkBothWays program's Python half, the
//     TEMPLATE_CASES, the report-shape case, the verify-block
//     cases (ran / opt-out / ran:false with the interpreter's
//     stderr), the unsupported class and for-in cases, the
//     process.exit case, the evidence cases (traced, 'none', and
//     a program that throws during its evidence run), the D1
//     bool pack and the A10 logical/division packs.
//   - For every case the port's emitted Python must match the JS
//     implementation's emitted text exactly and the full report
//     (clean / assumptions / unsupported / notes / verify) must
//     match the oracle's. Where the suite runs the translation,
//     the emitted Python runs under python3 and its stdout must
//     equal the original JS program's stdout under node (the
//     generator verified that equality against the oracle).
//   - The verify interpreter string is compared against this
//     machine's own python3 probe (it is the same probe the JS
//     implementation makes), never against a baked-in version.
//   - Throw cases: a bad evidence value and an unparseable
//     program throw out of the call, as in JS.
//
// Expected texts and reports were generated from the JS
// implementation (see test_translate_jspy_cases.h), never
// hand-derived.
//
// Build & run:  g++ -std=c++17 -Wall -Wextra test_translate_js.cpp -o test_translate_js && ./test_translate_js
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
#include "test_translate_jspy_cases.h"

using iroh::translate::JsOptions;
using iroh::translate::Result;
using iroh::translate::translate_js_to_python;

static int g_failures = 0;
static std::string g_root;  // absolute path of the repo root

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

static bool contains(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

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
      iroh::translate::detail::runCaptureTimeout(argv, input, 30000);
  ProcOut p;
  p.exitCode = r.spawnFailed ? -1 : (r.exited ? r.exitCode : -2);
  p.out = r.out;
  p.err = r.err;
  return p;
}

static ProcOut runPython(const std::string& code) {
  std::string file = writeTemp("prog.py", code);
  return runArgv({"python3", file}, "");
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

// The local python3 probe, transformed the way probePython does.
static std::string localPythonVersion() {
  ProcOut p = runArgv({"python3", "--version"}, "");
  std::string v = p.out + p.err;
  size_t b = v.find_first_not_of(" \t\r\n");
  size_t e = v.find_last_not_of(" \t\r\n");
  v = (b == std::string::npos) ? "" : v.substr(b, e - b + 1);
  if (v.rfind("Python ", 0) == 0) v = v.substr(7);
  return v;
}

int main() {
  char* tmp = std::getenv("TMPDIR");
  g_tmpdir = std::string(tmp ? tmp : "/tmp") + "/iroh-translate-js-test";
  std::filesystem::create_directories(g_tmpdir);
  std::error_code ec;
  std::filesystem::path rootPath = std::filesystem::canonical("..", ec);
  if (ec) {
    std::fprintf(stderr, "cannot locate the repo root from the cwd\n");
    return 1;
  }
  g_root = rootPath.string();
  std::string pyVersion = localPythonVersion();

  for (const JsPyCaseExpect& c : kJsPyCases) {
    JsOptions options;
    options.repoRoot = g_root;
    if (c.options == 1) {
      options.verifySet = true;
      options.verify = false;
    } else if (c.options == 2) {
      options.evidenceSet = true;
      options.evidence = "none";
    }
    Result r = translate_js_to_python(c.src, options);
    std::string what = std::string("case ") + c.name;
    CHECK_STR(r.code, c.code, (what + " code").c_str());
    CHECK(r.report.ok == c.ok);
    CHECK(r.report.from == "javascript");
    CHECK(r.report.to == "python");
    CHECK(r.report.staticOnly == false);
    checkVecEq(cleanVec(r), c.clean, what + " clean");
    checkVecEq(assumptionVec(r), c.assumptions, what + " assumptions");
    checkVecEq(unsVec(r), c.unsupported, what + " unsupported");
    checkVecEq(r.report.notes, c.notes, what + " notes");
    // Verify block.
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
    if (c.vInterpreter < 0) {
      CHECK(!v.hasInterpreter);
    } else {
      CHECK(v.hasInterpreter);
      CHECK_STR(v.interpreter, pyVersion,
                (what + " verify interpreter").c_str());
    }
    CHECK(v.hasExit == c.vHasExit);
    if (c.vHasExit) CHECK(v.exitCode == c.vExit);
    if (c.vStderr == nullptr && c.vStderrContains == nullptr) {
      CHECK(!v.hasStderr);
    } else {
      CHECK(v.hasStderr);
      if (c.vStderrContains != nullptr) {
        CHECK(contains(v.stderrText, c.vStderrContains));
      } else {
        CHECK_STR(v.stderrText, c.vStderr,
                  (what + " verify stderr").c_str());
      }
    }
    if (c.runStdout != nullptr) {
      ProcOut run = runPython(r.code);
      CHECK(run.exitCode == 0);
      CHECK_STR(run.out, c.runStdout, (what + " python stdout").c_str());
    }
    if (c.runFailsNotImplemented) {
      ProcOut run = runPython(r.code);
      CHECK(run.exitCode != 0);
      CHECK(contains(run.err, "NotImplementedError"));
    }
  }

  // Throw cases, mirroring the suite.
  {
    JsOptions options;
    options.repoRoot = g_root;
    options.evidenceSet = true;
    options.evidence = "sometimes";
    bool threw = false;
    try {
      translate_js_to_python("function add(a, b) { return a + b; }", options);
    } catch (const std::runtime_error& e) {
      threw = true;
      CHECK(contains(e.what(), "options.evidence must be 'trace' or 'none'"));
    }
    CHECK(threw);
  }
  {
    JsOptions options;
    options.repoRoot = g_root;
    bool threw = false;
    try {
      translate_js_to_python("let x = ;", options);
    } catch (const std::runtime_error& e) {
      threw = true;
      CHECK(contains(e.what(), "Unexpected token"));
    }
    CHECK(threw);
  }

  if (g_failures == 0) {
    std::printf("test_translate_js: all translator checks passed\n");
    return 0;
  }
  std::fprintf(stderr, "test_translate_js: %d failure(s)\n", g_failures);
  return 1;
}
