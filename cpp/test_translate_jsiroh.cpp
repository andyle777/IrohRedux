// Behavioural tests for the C++ port of the translator's
// JavaScript -> IrohScript and JavaScript -> BASIC legs
// (makeIrohJSEmitter in src/translate.js, ported in
// iroh_translate_js.hpp), drawn from the JavaScript suite
// (tests/translate-irohscript.test.js):
//
//   - The suite's JS -> IrohScript cases (add function, if/else,
//     booleans, the Amendment A3 for-loop desugar, A2 while, the
//     A5 do-while minted-flag family incl. the collision and
//     nesting cases, modulo) and JS -> BASIC cases (A5 do-while,
//     GOSUB subroutines, FOR loops, DIM arrays, the recursive and
//     call-in-condition honest stubs, A4 while).
//   - The Amendment A6 for-of pack for both targets (literal
//     unrolling, the BASIC DIM walk, nested minting, the GOSUB
//     lift interaction, the reassigned-variable and for-in stubs).
//   - For every case the port's emitted text must match the JS
//     implementation's emitted text exactly and the full report
//     JSON must match the oracle's. Where the suite runs the
//     translation, the emitted program runs under the same
//     interpreter the suite uses (the IrohScript CLI / basic.py)
//     and its stdout must equal the suite's expected stdout.
//   - The shared JS front half's throw behaviour: a bad
//     options.evidence value and an unparseable source both throw.
//
// Expected texts and reports were generated from the JS
// implementation (see test_translate_jsiroh_cases.h), never
// hand-derived; expected run output is the suite's own.
//
// Build & run:  g++ -std=c++17 -Wall -Wextra test_translate_jsiroh.cpp -o test_translate_jsiroh && ./test_translate_jsiroh
// (or `make test` in this directory).

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>

#include "iroh_translate_js.hpp"
#include "test_translate_jsiroh_cases.h"

using iroh::translate::JsOptions;
using iroh::translate::Result;
using iroh::translate::translate_js_to_basic;
using iroh::translate::translate_js_to_irohscript;

static int g_failures = 0;
static std::string g_tmpdir;
static std::string g_root;  // repo root
static std::string g_home;  // repo's irohscript/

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

// ------------------------------------------------------------------
// Report serialization in the oracle's JSON.stringify shape and
// key order (ok, from, to, staticOnly, clean, assumptions,
// unsupported, notes, verify).
// ------------------------------------------------------------------

static std::string jsonStr(const std::string& s) {
  std::string out = "\"";
  for (char ch : s) {
    unsigned char c = static_cast<unsigned char>(ch);
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out += ch;
        }
    }
  }
  out += "\"";
  return out;
}

static std::string reportJson(const Result& r) {
  const iroh::translate::Report& rep = r.report;
  std::string out = "{\"ok\":";
  out += rep.ok ? "true" : "false";
  out += ",\"from\":" + jsonStr(rep.from);
  out += ",\"to\":" + jsonStr(rep.to);
  out += ",\"staticOnly\":";
  out += rep.staticOnly ? "true" : "false";
  out += ",\"clean\":[";
  bool first = true;
  for (const auto& c : rep.clean) {
    if (!first) out += ",";
    first = false;
    out += "{\"construct\":" + jsonStr(c.construct) +
           ",\"count\":" + std::to_string(c.count) +
           ",\"detail\":" + jsonStr(c.detail) + "}";
  }
  out += "],\"assumptions\":[";
  first = true;
  for (const auto& a : rep.assumptions) {
    if (!first) out += ",";
    first = false;
    out += "{\"what\":" + jsonStr(a.what);
    if (!a.evidence.empty()) out += ",\"evidence\":" + jsonStr(a.evidence);
    out += "}";
  }
  out += "],\"unsupported\":[";
  first = true;
  for (const auto& u : rep.unsupported) {
    if (!first) out += ",";
    first = false;
    out += "{\"construct\":" + jsonStr(u.construct) +
           ",\"message\":" + jsonStr(u.message) + "}";
  }
  out += "],\"notes\":[";
  first = true;
  for (const auto& n : rep.notes) {
    if (!first) out += ",";
    first = false;
    out += jsonStr(n);
  }
  out += "]";
  if (rep.hasVerify) {
    const iroh::translate::Verify& v = rep.verify;
    out += ",\"verify\":{\"attempted\":";
    out += v.attempted ? "true" : "false";
    out += ",\"ran\":";
    out += !v.hasRun ? "null" : (v.ran ? "true" : "false");
    if (v.hasReason) out += ",\"reason\":" + jsonStr(v.reason);
    if (v.hasInterpreter) out += ",\"interpreter\":" + jsonStr(v.interpreter);
    if (v.hasExit) out += ",\"exit\":" + std::to_string(v.exitCode);
    if (v.hasStderr) out += ",\"stderr\":" + jsonStr(v.stderrText);
    out += "}";
  }
  out += "}";
  return out;
}

// ------------------------------------------------------------------
// Process helpers: the suite runs emitted IrohScript through the
// Python CLI (cwd = irohscript/) and emitted BASIC through the
// BASIC_RUNNER snippet against basic.py. Same routes here, via a
// shell with redirected files.
// ------------------------------------------------------------------

struct ProcOut {
  int exitCode;
  std::string out;
  std::string err;
};

static std::string readFile(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f),
                     std::istreambuf_iterator<char>());
}

static std::string writeTemp(const std::string& name,
                             const std::string& content) {
  std::string path = g_tmpdir + "/" + name;
  std::ofstream f(path, std::ios::binary);
  f << content;
  f.close();
  return path;
}

static ProcOut runShell(const std::string& cmd, const std::string& input) {
  std::string inFile = writeTemp("in.txt", input);
  std::string outFile = g_tmpdir + "/out.txt";
  std::string errFile = g_tmpdir + "/err.txt";
  std::string full = cmd + " < " + inFile + " > " + outFile + " 2> " + errFile;
  int status = std::system(full.c_str());
  ProcOut p;
  p.exitCode = (status != -1 && WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
  p.out = readFile(outFile);
  p.err = readFile(errFile);
  return p;
}

static ProcOut runIrohscript(const std::string& code) {
  std::string file = writeTemp("prog.iroh", code);
  return runShell("cd " + g_home + " && python3 -m src.cli run " + file, "");
}

// The suite's BASIC_RUNNER (tests/translate-irohscript.test.js).
static ProcOut runBasic(const std::string& code) {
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
  return runShell("python3 -c '" + runner + "' " + file, "");
}

int main() {
  char* tmp = std::getenv("TMPDIR");
  g_tmpdir = std::string(tmp ? tmp : "/tmp") + "/iroh-translate-jsiroh-test";
  std::filesystem::create_directories(g_tmpdir);
  std::error_code ec;
  std::filesystem::path rootPath = std::filesystem::canonical("..", ec);
  if (ec) {
    std::fprintf(stderr, "cannot locate the repo root from the cwd\n");
    return 1;
  }
  g_root = rootPath.string();
  std::filesystem::path homePath =
      std::filesystem::canonical("../irohscript", ec);
  if (ec) {
    std::fprintf(stderr, "cannot locate ../irohscript from the cwd\n");
    return 1;
  }
  g_home = homePath.string();

  for (const JsIrohCase& c : JSIROH_CASES) {
    JsOptions options;
    options.repoRoot = g_root;
    if (c.opts == 1) {
      options.evidenceSet = true;
      options.evidence = "none";
    }
    Result r = std::string(c.to) == "irohscript"
                   ? translate_js_to_irohscript(c.src, options)
                   : translate_js_to_basic(c.src, options);
    std::string what = std::string("case ") + c.name;
    CHECK_STR(r.code, c.code, (what + " code").c_str());
    CHECK_STR(reportJson(r), c.report, (what + " report").c_str());
    if (c.run[0] != '\0') {
      ProcOut run = std::string(c.to) == "irohscript" ? runIrohscript(r.code)
                                                      : runBasic(r.code);
      CHECK(run.exitCode == 0);
      CHECK_STR(run.out, c.run, (what + " run stdout").c_str());
    }
  }

  // The shared front half's throws (same checks as the JS -> Python
  // battery): a bad evidence value, and an unparseable source.
  {
    JsOptions options;
    options.repoRoot = g_root;
    options.evidenceSet = true;
    options.evidence = "bogus";
    bool threw = false;
    std::string msg;
    try {
      translate_js_to_irohscript("let x = 1;", options);
    } catch (const std::exception& e) {
      threw = true;
      msg = e.what();
    }
    CHECK(threw);
    CHECK(msg.find("options.evidence must be 'trace' or 'none'") !=
          std::string::npos);
  }
  {
    JsOptions options;
    options.repoRoot = g_root;
    bool threw = false;
    try {
      translate_js_to_basic("let = ;", options);
    } catch (const std::exception&) {
      threw = true;
    }
    CHECK(threw);
  }

  if (g_failures == 0) {
    std::printf("test_translate_jsiroh: all checks passed\n");
    return 0;
  }
  std::fprintf(stderr, "test_translate_jsiroh: %d failure(s)\n", g_failures);
  return 1;
}
