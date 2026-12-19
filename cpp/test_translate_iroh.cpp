// Behavioural tests for the C++ port of the translator's
// IrohScript -> JavaScript and BASIC -> JavaScript legs
// (iroh_translate_iroh.hpp), drawn from the JavaScript suite
// (tests/translate-irohscript.test.js):
//
//   - The suite's IrohScript -> JS cases verbatim (add function,
//     legacy ACTION, bare LOOP stub, conditional LOOP, zero-trip
//     LOOP) plus oracle-generated probes for the emitter shapes
//     the suite exercises only in other legs (StructDef / EnumDef,
//     typed LET defaults, MOD, INTENT, IMPORT, unary/member).
//   - The suite's BASIC -> JS cases verbatim: the shipped
//     examples, WHILE/WEND, INPUT, the Amendment A7 GOTO dispatch
//     machine and its stubs, the A8 program-wide namespace, the
//     A9 unwritten reads, the A11/A12 flat-scope hoists and the
//     A13 print-parity pack.
//   - For every case the port's emitted JavaScript must match the
//     JS implementation's emitted text exactly and the full report
//     (clean / unsupported / notes) must match the oracle's. Where
//     the suite runs the translation, the emitted program runs
//     under node and its stdout must equal the suite's expected
//     stdout; where the suite checks interpreter parity, the
//     original runs under basic.py and must agree byte for byte.
//   - The suite's compile-error case: a bad IrohScript program
//     throws out of the call with the bridge's message shape.
//
// Expected texts and reports were generated from the JS
// implementation (see test_translate_iroh_cases.h), never
// hand-derived.
//
// Build & run:  g++ -std=c++17 -Wall -Wextra test_translate_iroh.cpp -o test_translate_iroh && ./test_translate_iroh
// (or `make test` in this directory).

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "iroh_translate_iroh.hpp"
#include "test_translate_iroh_cases.h"

using iroh::translate::BridgeOptions;
using iroh::translate::Result;
using iroh::translate::translate_basic_to_js;
using iroh::translate::translate_irohscript_to_js;

static int g_failures = 0;
static std::string g_home;  // absolute path of the repo's irohscript/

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

// ------------------------------------------------------------------
// Process helpers (the JS suite runs translated code the same way:
// node for JavaScript, basic.py for the BASIC originals).
// ------------------------------------------------------------------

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
  iroh::translate::detail::CaptureResult r =
      iroh::translate::detail::runCapture(argv, input);
  ProcOut p;
  p.exitCode = r.spawnErrno != 0 ? -1 : r.exitCode;
  p.out = r.out;
  p.err = r.err;
  return p;
}

static ProcOut runNode(const std::string& code, const std::string& input) {
  std::string file = writeTemp("prog.js", code);
  return runArgv({"node", file}, input);
}

// The suite's BASIC_RUNNER (tests/translate-irohscript.test.js).
static ProcOut runBasic(const std::string& code, const std::string& input) {
  std::string file = writeTemp("prog.bas", code);
  std::string runner =
      "import sys\n"
      "sys.path.insert(0, \"" +
      g_home +
      "/src\")\n"
      "from basic import BasicInterpreter, parse_program\n"
      "prog = parse_program(open(sys.argv[1]).read())\n"
      "it = BasicInterpreter()\n"
      "it.run(prog)\n"
      "sys.stdout.write(\"\\n\".join(it.output))\n"
      "sys.stdout.write(\"\\n\") if it.output else None";
  return runArgv({"python3", "-c", runner, file}, input);
}

static std::vector<std::string> cleanVec(const Result& r) {
  std::vector<std::string> out;
  for (const auto& c : r.report.clean) {
    out.push_back(c.construct + "|" + std::to_string(c.count) + "|" + c.detail);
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
  g_tmpdir = std::string(tmp ? tmp : "/tmp") + "/iroh-translate-iroh-test";
  std::filesystem::create_directories(g_tmpdir);
  std::error_code ec;
  std::filesystem::path homePath =
      std::filesystem::canonical("../irohscript", ec);
  if (ec) {
    std::fprintf(stderr, "cannot locate ../irohscript from the cwd\n");
    return 1;
  }
  g_home = homePath.string();
  BridgeOptions options;
  options.irohscriptHome = g_home;

  for (const IrohCaseExpect& c : kIrohCases) {
    Result r = std::string(c.from) == "irohscript"
                   ? translate_irohscript_to_js(c.src, options)
                   : translate_basic_to_js(c.src, options);
    std::string what = std::string("case ") + c.name;
    CHECK_STR(r.code, c.code, (what + " code").c_str());
    CHECK(r.report.ok == c.ok);
    CHECK(r.report.from == c.from);
    CHECK(r.report.to == "javascript");
    CHECK(r.report.staticOnly == true);
    checkVecEq(cleanVec(r), c.clean, what + " clean");
    checkVecEq(unsVec(r), c.unsupported, what + " unsupported");
    checkVecEq(r.report.notes, c.notes, what + " notes");
    if (c.stdoutText != nullptr) {
      ProcOut run = runNode(r.code, c.input ? c.input : "");
      CHECK(run.exitCode == 0);
      CHECK_STR(run.out, c.stdoutText, (what + " node stdout").c_str());
      if (c.basicParity) {
        ProcOut basic = runBasic(c.src, c.input ? c.input : "");
        CHECK(basic.exitCode == 0);
        CHECK_STR(basic.out, run.out, (what + " basic parity").c_str());
      }
    } else if (c.basicParity) {
      // Interpreter-parity-only case: the emitted program and the
      // interpreter must agree byte for byte (the suite's check).
      ProcOut run = runNode(r.code, "");
      CHECK(run.exitCode == 0);
      ProcOut basic = runBasic(c.src, "");
      CHECK(basic.exitCode == 0);
      CHECK_STR(run.out, basic.out, (what + " node vs basic").c_str());
    }
  }

  // The suite's compile-error case: the bridge failure throws out
  // of the call with the JS message shape.
  {
    bool threw = false;
    try {
      translate_irohscript_to_js("LET x = ", options);
    } catch (const std::runtime_error& e) {
      threw = true;
      CHECK(contains(e.what(),
                     "Iroh.translate: IrohScript failed: CompileError:"));
    }
    CHECK(threw);
  }

  if (g_failures == 0) {
    std::printf("test_translate_iroh: all translator checks passed\n");
    return 0;
  }
  std::fprintf(stderr, "test_translate_iroh: %d failure(s)\n", g_failures);
  return 1;
}
