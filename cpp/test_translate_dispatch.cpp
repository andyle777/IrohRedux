// Behavioural tests for the C++ port of the translator's
// translate() dispatch (iroh_translate_dispatch.hpp): the
// direct legs routed by (from, to) and the two-hop composition
// via JavaScript, drawn from the JavaScript suite
// (tests/translate-irohscript.test.js, two-hop section, the
// BASIC-with-END pack and the Amendment A4/A5 WHILE packs;
// tests/translate.test.js for the Python -> C++ report check).
//
//   - For every case the port's emitted text must match the JS
//     implementation's emitted text exactly and the full report
//     JSON must match the oracle's — including the merged
//     assumptions/notes and the two-hop note's wording (both the
//     traced and the evidence:'none' variants).
//   - The stopped-at-the-first-leg case: a source whose
//     -> JavaScript leg is not ok comes back with report.to
//     rewritten to the requested target and the stop note
//     appended, exactly as in JS.
//   - Where the suite runs the translation, the emitted program
//     runs under the suite's own interpreter for its language
//     and its stdout must equal the suite's expected stdout.
//   - The validation throws, in the JS order: unknown target
//     (an absent target reports as 'undefined'), from === to,
//     unknown source — and the target check firing before the
//     source check when both are wrong.
//
// Expected texts and reports were generated from the JS
// implementation (see test_translate_dispatch_cases.h), never
// hand-derived; expected run output is the suite's own.
//
// One exception to the exact-match rule above: a report's verify
// block names the probing machine's Python version verbatim.
// That version is a property of the machine, not of the
// translation — the JS suite asserts only its shape
// (/^\d+\.\d+\.\d+$/, tests/translate.test.js) — so the report
// comparison masks it on both sides (maskInterpreter below).
// Without the mask the goldens, frozen on the generation
// machine's Python 3.12.3, fail on any other patch version.
//
// Build & run:  g++ -std=c++17 -Wall -Wextra test_translate_dispatch.cpp -o test_translate_dispatch && ./test_translate_dispatch
// (or `make test` in this directory).

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>

#include "iroh_translate_dispatch.hpp"
#include "test_translate_dispatch_cases.h"

using iroh::translate::Result;
using iroh::translate::TranslateOptions;
using iroh::translate::translate;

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

// Replace the version value of a report's "interpreter":"X.Y.Z"
// with "*" (see the header note). A no-op when the key is absent.
static std::string maskInterpreter(const std::string& json) {
  const std::string key = "\"interpreter\":\"";
  std::string::size_type at = json.find(key);
  if (at == std::string::npos) return json;
  std::string::size_type begin = at + key.size();
  std::string::size_type end = json.find('"', begin);
  if (end == std::string::npos) return json;
  return json.substr(0, begin) + "*" + json.substr(end);
}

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
// unsupported, notes, verify) — same serializer as
// test_translate_jsiroh.cpp.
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
// Process helpers: the suite runs translated code under node
// (JavaScript), python3 (Python), the IrohScript CLI and
// basic.py. Same routes here, via a shell with redirected files.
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

static ProcOut runEmitted(const std::string& kind, const std::string& code) {
  if (kind == "node") {
    std::string file = writeTemp("prog.js", code);
    return runShell("node " + file, "");
  }
  if (kind == "python") {
    std::string file = writeTemp("prog.py", code);
    return runShell("python3 " + file, "");
  }
  if (kind == "irohscript") {
    std::string file = writeTemp("prog.iroh", code);
    return runShell("cd " + g_home + " && python3 -m src.cli run " + file, "");
  }
  // basic: the suite's BASIC_RUNNER against basic.py.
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

static std::string throwMessage(const std::string& src,
                                const TranslateOptions& options) {
  try {
    translate(src, options);
  } catch (const std::exception& e) {
    return e.what();
  }
  return "";
}

int main() {
  char* tmp = std::getenv("TMPDIR");
  g_tmpdir = std::string(tmp ? tmp : "/tmp") + "/iroh-translate-dispatch-test";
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

  for (const DispatchCase& c : DISPATCH_CASES) {
    TranslateOptions options;
    options.from = c.from;
    options.hasTo = true;
    options.to = c.to;
    options.js.repoRoot = g_root;
    options.bridge.irohscriptHome = g_home;
    if (c.opts == 1) {
      options.js.evidenceSet = true;
      options.js.evidence = "none";
    }
    Result r = translate(c.src, options);
    std::string what = std::string("case ") + c.name;
    CHECK_STR(r.code, c.code, (what + " code").c_str());
    CHECK_STR(maskInterpreter(reportJson(r)), maskInterpreter(c.report),
              (what + " report").c_str());
    if (c.runKind[0] != '\0') {
      ProcOut run = runEmitted(c.runKind, r.code);
      CHECK(run.exitCode == 0);
      CHECK_STR(run.out, c.run, (what + " run stdout").c_str());
    }
  }

  // Validation throws, in the JS order (target, sameness, source).
  {
    TranslateOptions o;
    o.hasTo = true;
    o.to = "bogus";
    CHECK_STR(throwMessage("let x = 1;", o),
              "Iroh.translate: unknown target 'bogus' — use 'python', 'cpp', "
              "'javascript', 'irohscript' or 'basic'",
              "unknown target");
  }
  {
    TranslateOptions o;  // no target at all: JS reports 'undefined'
    CHECK_STR(throwMessage("let x = 1;", o),
              "Iroh.translate: unknown target 'undefined' — use 'python', "
              "'cpp', 'javascript', 'irohscript' or 'basic'",
              "absent target");
  }
  {
    TranslateOptions o;
    o.from = "python";
    o.hasTo = true;
    o.to = "python";
    CHECK_STR(throwMessage("x = 1", o),
              "Iroh.translate: from and to are both 'python'", "from == to");
  }
  {
    TranslateOptions o;
    o.from = "bogus";
    o.hasTo = true;
    o.to = "python";
    CHECK_STR(throwMessage("x = 1", o),
              "Iroh.translate: unknown source 'bogus' — use 'javascript', "
              "'python', 'cpp', 'irohscript' or 'basic'",
              "unknown source");
  }
  {
    // Both wrong: the target check fires first, as in JS.
    TranslateOptions o;
    o.from = "bogus";
    o.hasTo = true;
    o.to = "bogus";
    CHECK_STR(throwMessage("x = 1", o),
              "Iroh.translate: unknown target 'bogus' — use 'python', 'cpp', "
              "'javascript', 'irohscript' or 'basic'",
              "target check precedes source check");
  }

  if (g_failures == 0) {
    std::printf("test_translate_dispatch: all checks passed\n");
    return 0;
  }
  std::fprintf(stderr, "test_translate_dispatch: %d failure(s)\n", g_failures);
  return 1;
}
