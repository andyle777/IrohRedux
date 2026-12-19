// Behavioural tests for the C++ port of the translator's
// C++ -> JavaScript leg (iroh_translate.hpp), drawn from the
// JavaScript suite (tests/translate.test.js) and from reference
// outputs produced by the JS implementation itself, so the port is
// checked against the same inputs and the same expectations as the
// oracle:
//
//   - The seven checkCppToJs cases from tests/translate.test.js,
//     verbatim: the port's emitted JavaScript must match the JS
//     implementation's emitted text exactly, must run under node
//     with the suite's expected stdout, and the original C++ must
//     compile under g++ and produce the same stdout (the suite's
//     "C++ original" companion tests).
//   - The suite's out-of-subset case (raw pointers / new): the
//     report must say ok:false with a non-empty unsupported list.
//   - Exact-text probes for constructs the suite exercises only in
//     other legs (switch, do-while, globals, default parameters,
//     member calls, JS number formatting, char literals, ternary),
//     with expected text taken from the JS implementation's output.
//
// Run 3: the six divergences slice 1 originally replicated from
// the JS oracle (inverted BIN_LEVELS precedence, the cout-flatten
// failure that followed, substr -> substring, uninitialised
// default vector/string bindings, tokenizer errors escaping the
// driver, suffixed literals emitting as NaN) were fixed on the JS
// side first and then here; the probes below pin the CORRECTED
// behaviour, cross-checked against the C++ originals under g++.
//
// Build & run:  g++ -std=c++17 -Wall -Wextra test_translate.cpp -o test_translate && ./test_translate
// (or `make test` in this directory).

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "iroh_translate.hpp"

using iroh::translate::CppParseError;
using iroh::translate::Result;
using iroh::translate::translate_cpp_to_js;

static int g_failures = 0;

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
// Process helpers (the JS suite runs translated code the same way:
// node for JavaScript, g++ for the C++ originals).
// ------------------------------------------------------------------

static std::string g_tmpdir;

static std::string writeTemp(const std::string& name, const std::string& content) {
  std::string path = g_tmpdir + "/" + name;
  std::ofstream f(path, std::ios::binary);
  f << content;
  f.close();
  return path;
}

struct RunResult {
  int status = -1;
  std::string out;
};

static RunResult runCapture(const std::string& cmd) {
  RunResult r;
  FILE* pipe = popen(cmd.c_str(), "r");
  if (!pipe) return r;
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof(buf), pipe)) > 0) r.out.append(buf, n);
  int rc = pclose(pipe);
  r.status = WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
  return r;
}

static RunResult runJs(const std::string& code) {
  std::string path = writeTemp("prog.js", code);
  return runCapture("node " + path + " 2>/dev/null");
}

static RunResult runCppOriginal(const std::string& code) {
  std::string src = writeTemp("prog.cpp", code);
  std::string bin = g_tmpdir + "/prog.bin";
  RunResult build = runCapture("g++ -std=c++17 -O0 -o " + bin + " " + src + " 2>/dev/null");
  if (build.status != 0) return build;
  return runCapture(bin);
}

// ------------------------------------------------------------------
// The JS suite's checkCppToJs, verbatim cases.
// ------------------------------------------------------------------

static void checkCppToJs(const char* name, const std::string& cpp,
                         const std::string& expectedStdout,
                         const std::string& expectedCode) {
  Result out = translate_cpp_to_js(cpp);
  if (!out.report.ok) {
    std::fprintf(stderr, "FAIL %s: report not ok (%zu unsupported)\n", name,
                 out.report.unsupported.size());
    ++g_failures;
  }
  CHECK(out.report.staticOnly);
  CHECK_STR(out.code, expectedCode, name);
  RunResult run = runJs(out.code);
  CHECK(run.status == 0);
  CHECK_STR(run.out, expectedStdout, name);
  RunResult orig = runCppOriginal(cpp);
  CHECK(orig.status == 0);
  CHECK_STR(orig.out, expectedStdout, name);
}

static const char* kStaticNote =
    "Static-only leg: there is no tracer for C++, so this translation uses "
    "the source alone — no runtime types, no branch evidence.";
static const char* kMainNote =
    "int main() is unwrapped: its body becomes the top-level program (its "
    "`return` is dropped).";

int main() {
  char tmpl[] = "/tmp/iroh_test_translate_XXXXXX";
  const char* dir = mkdtemp(tmpl);
  if (!dir) {
    std::fprintf(stderr, "test_translate: cannot create temp dir\n");
    return 1;
  }
  g_tmpdir = dir;

  // --- The seven suite cases -------------------------------------
  checkCppToJs(
      "functions and arithmetic",
      "#include <iostream>\nint add(int a, int b) { return a + b; }\nint main() { std::cout << add(2, 3) << std::endl; return 0; }\n",
      "5\n",
      "function add(a, b) {\n  return (a + b);\n}\nconsole.log(add(2, 3));\n");
  checkCppToJs(
      "for loop with a sum",
      "#include <iostream>\nint main() { int s = 0; for (int i = 1; i <= 5; i++) { s += i; } std::cout << s << std::endl; return 0; }\n",
      "15\n",
      "let s = 0;\nfor (let i = 1; (i <= 5); (i++)) {\n  s += i;\n}\nconsole.log(s);\n");
  checkCppToJs(
      "while loop and if/else if/else",
      "#include <iostream>\nint sign(int n) { if (n > 0) { return 1; } else if (n < 0) { return -1; } else { return 0; } }\nint main() { std::cout << sign(5) << std::endl; std::cout << sign(-2) << std::endl; std::cout << sign(0) << std::endl; return 0; }\n",
      "1\n-1\n0\n",
      "function sign(n) {\n  if ((n > 0)) {\n    return 1;\n  } else if ((n < 0)) {\n    return (-1);\n  } else {\n    return 0;\n  }\n}\nconsole.log(sign(5));\nconsole.log(sign((-2)));\nconsole.log(sign(0));\n");
  checkCppToJs(
      "vectors and range-for",
      "#include <iostream>\n#include <vector>\nint main() { std::vector<int> xs = {3, 1, 2}; int s = 0; for (int x : xs) { s += x; } std::cout << s << std::endl; std::cout << xs.size() << std::endl; return 0; }\n",
      "6\n3\n",
      "let xs = [3, 1, 2];\nlet s = 0;\nlet x;\nfor (x of xs) {\n  s += x;\n}\nconsole.log(s);\nconsole.log(xs.length);\n");
  checkCppToJs(
      "strings and cout chains",
      "#include <iostream>\n#include <string>\nint main() { std::string name = \"world\"; std::cout << \"hello \" << name << std::endl; return 0; }\n",
      "hello world\n",
      "let name = \"world\";\nconsole.log(\"hello \" + name);\n");
  checkCppToJs(
      "std::pow and std::to_string",
      "#include <iostream>\n#include <cmath>\n#include <string>\nint main() { std::cout << std::pow(2, 3) << std::endl; std::cout << std::to_string(42) << std::endl; return 0; }\n",
      "8\n42\n",
      "console.log((2 ** 3));\nconsole.log(String(42));\n");
  checkCppToJs(
      "try/catch",
      "#include <iostream>\n#include <stdexcept>\nint main() { try { throw std::runtime_error(\"boom\"); } catch (const std::exception& e) { std::cout << \"caught\" << std::endl; } return 0; }\n",
      "caught\n",
      "try {\n  throw new Error(\"boom\");\n} catch (e) {\n  console.log(\"caught\");\n}\n");

  // Report shape on the first suite case: notes in order, the
  // functions clean entry, no assumptions.
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\nint add(int a, int b) { return a + b; }\nint main() { std::cout << add(2, 3) << std::endl; return 0; }\n");
    CHECK(out.report.from == "cpp");
    CHECK(out.report.to == "javascript");
    CHECK(out.report.notes.size() == 3);
    if (out.report.notes.size() == 3) {
      CHECK_STR(out.report.notes[0], kStaticNote, "notes[0]");
      CHECK_STR(out.report.notes[1],
                "Preprocessor lines are skipped (they have no JS equivalent): #include <iostream>",
                "notes[1]");
      CHECK_STR(out.report.notes[2], kMainNote, "notes[2]");
    }
    CHECK(out.report.clean.size() == 1);
    if (out.report.clean.size() == 1) {
      CHECK(out.report.clean[0].construct == "functions");
      CHECK(out.report.clean[0].count == 2);  // add + main, as the oracle counts
      CHECK(out.report.clean[0].detail == "function definitions translated");
    }
    CHECK(out.report.assumptions.empty());
  }

  // The range-for note rides along on the vectors case.
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\n#include <vector>\nint main() { std::vector<int> xs = {3, 1, 2}; int s = 0; for (int x : xs) { s += x; } std::cout << s << std::endl; return 0; }\n");
    CHECK(out.report.notes.size() == 4);
    if (out.report.notes.size() == 4) {
      CHECK_STR(out.report.notes[3],
                "C++ range-for variables are loop-scoped; the translation declares them before the loop to match C++ scope (JS for-of would scope them to the loop).",
                "forscope note");
    }
  }

  // --- The suite's out-of-subset case -----------------------------
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\nint main() { int* p = new int(3); std::cout << *p << std::endl; return 0; }\n");
    CHECK(!out.report.ok);
    CHECK(out.report.staticOnly);
    CHECK(out.report.unsupported.size() == 1);
    if (out.report.unsupported.size() == 1) {
      CHECK(out.report.unsupported[0].construct == "C++ subset parser");
      CHECK_STR(out.report.unsupported[0].message,
                "could not parse the C++ source: 'new' is not in the v1 subset",
                "new unsupported");
    }
    CHECK_STR(out.code,
              "throw new Error(\"IrohRedux: could not parse the C++ source: 'new' is not in the v1 subset\");\n",
              "new fallback code");
  }

  // --- Exact-text probes (expected text from the JS oracle) -------

  // Precedence: BIN_LEVELS runs loosest-first, so 1 + 2 * 3 parses
  // as (1 + (2 * 3)) and the emitted program prints C++'s 7.
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\nint main() { int x = 1 + 2 * 3; std::cout << x << std::endl; return 0; }\n");
    CHECK(out.report.ok);
    CHECK_STR(out.code, "let x = (1 + (2 * 3));\nconsole.log(x);\n", "precedence code");
    RunResult run = runJs(out.code);
    CHECK_STR(run.out, "7\n", "precedence stdout");
    RunResult orig = runCppOriginal(
        "#include <iostream>\nint main() { int x = 1 + 2 * 3; std::cout << x << std::endl; return 0; }\n");
    CHECK_STR(orig.out, "7\n", "precedence original stdout");
  }

  // Switch + do-while.
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\nint main() { int n = 2; switch (n) { case 1: std::cout << \"one\" << std::endl; break; case 2: std::cout << \"two\" << std::endl; break; default: std::cout << \"other\" << std::endl; } int i = 0; do { i++; } while (i < 3); std::cout << i << std::endl; return 0; }\n");
    CHECK(out.report.ok);
    CHECK_STR(out.code,
              "let n = 2;\nswitch (n) {\n  case 1:\n    console.log(\"one\");\n    break;\n  case 2:\n    console.log(\"two\");\n    break;\n  default:\n    console.log(\"other\");\n}\nlet i = 0;\ndo {\n  (i++);\n} while ((i < 3));\nconsole.log(i);\n",
              "switch/do code");
    RunResult run = runJs(out.code);
    CHECK_STR(run.out, "two\n3\n", "switch/do stdout");
  }

  // Globals and default parameters; clean counts both functions.
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\nint g = 7;\nint add(int a, int b = 10) { return a + b; }\nint main() { std::cout << add(g) << std::endl; std::cout << add(1, 2) << std::endl; return 0; }\n");
    CHECK(out.report.ok);
    CHECK_STR(out.code,
              "let g = 7;\nfunction add(a, b = 10) {\n  return (a + b);\n}\nconsole.log(add(g));\nconsole.log(add(1, 2));\n",
              "globals/defaults code");
    CHECK(out.report.clean.size() == 1 && out.report.clean[0].count == 2);
    RunResult run = runJs(out.code);
    CHECK_STR(run.out, "17\n3\n", "globals/defaults stdout");
  }

  // JS number formatting: fixed/exponential thresholds.
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\nint main() { std::cout << 1.5 << std::endl; std::cout << 0.0000001 << std::endl; std::cout << 1000000000000000000000 << std::endl; std::cout << 2.5e-7 << std::endl; std::cout << 1000000 << std::endl; return 0; }\n");
    CHECK(out.report.ok);
    CHECK_STR(out.code,
              "console.log(1.5);\nconsole.log(1e-7);\nconsole.log(1e+21);\nconsole.log(2.5e-7);\nconsole.log(1000000);\n",
              "numbers code");
    RunResult run = runJs(out.code);
    CHECK_STR(run.out, "1.5\n1e-7\n1e+21\n2.5e-7\n1000000\n", "numbers stdout");
  }

  // Char literal, ternary, unary.
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\nint main() { char c = 'a'; int n = 5; std::cout << c << std::endl; std::cout << (n > 3 ? \"big\" : \"small\") << std::endl; std::cout << -n << std::endl; std::cout << !true << std::endl; return 0; }\n");
    CHECK(out.report.ok);
    CHECK_STR(out.code,
              "let c = \"a\";\nlet n = 5;\nconsole.log(c);\nconsole.log(((n > 3) ? \"big\" : \"small\"));\nconsole.log((-n));\nconsole.log((!true));\n",
              "char/ternary code");
    RunResult run = runJs(out.code);
    CHECK_STR(run.out, "a\nbig\n-5\nfalse\n", "char/ternary stdout");
  }

  // Members: values reach cout through variables, and substr
  // takes a length — "ell", as C++ gives.
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\n#include <vector>\n#include <string>\nint main() { std::vector<int> xs = {}; xs.push_back(4); xs.push_back(5); int t = xs[0] + xs[1]; std::cout << t << std::endl; std::string s = \"hello\"; std::cout << s.substr(1, 3) << std::endl; int u = std::stoi(\"42\") + 1; std::cout << u << std::endl; return 0; }\n");
    CHECK(out.report.ok);
    CHECK_STR(out.code,
              "let xs = [];\nxs.push(4);\nxs.push(5);\nlet t = (xs[0] + xs[1]);\nconsole.log(t);\nlet s = \"hello\";\nconsole.log(s.substr(1, 3));\nlet u = (parseInt(\"42\", 10) + 1);\nconsole.log(u);\n",
              "members code");
    RunResult run = runJs(out.code);
    CHECK_STR(run.out, "9\nell\n43\n", "members stdout");
  }

  // Members, the full program: a default-constructed vector emits
  // an initialised array, and additive cout arguments flatten into
  // the chain — this exact program was stubbed as unsupported
  // before the run-3 fixes.
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\n#include <vector>\n#include <string>\nint main() { std::vector<int> xs; xs.push_back(4); xs.push_back(5); std::cout << xs[0] + xs[1] << std::endl; std::string s = \"hello\"; std::cout << s.substr(1, 3) << std::endl; std::cout << std::stoi(\"42\") + 1 << std::endl; return 0; }\n");
    CHECK(out.report.ok);
    CHECK_STR(out.code,
              "let xs = [];\nxs.push(4);\nxs.push(5);\nconsole.log((xs[0] + xs[1]));\nlet s = \"hello\";\nconsole.log(s.substr(1, 3));\nconsole.log((parseInt(\"42\", 10) + 1));\n",
              "members-full code");
    RunResult run = runJs(out.code);
    CHECK_STR(run.out, "9\nell\n43\n", "members-full stdout");
    RunResult orig = runCppOriginal(
        "#include <iostream>\n#include <vector>\n#include <string>\nint main() { std::vector<int> xs; xs.push_back(4); xs.push_back(5); std::cout << xs[0] + xs[1] << std::endl; std::string s = \"hello\"; std::cout << s.substr(1, 3) << std::endl; std::cout << std::stoi(\"42\") + 1 << std::endl; return 0; }\n");
    CHECK_STR(orig.out, "9\nell\n43\n", "members-full original stdout");
  }

  // Suffixed literals: the suffix is consumed but excluded from
  // the token text, so 10u is 10, not NaN.
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\nint main() { unsigned int a = 10u; long b = 20L; std::cout << a + b << std::endl; std::cout << 5ull << std::endl; return 0; }\n");
    CHECK(out.report.ok);
    CHECK_STR(out.code,
              "let a = 10;\nlet b = 20;\nconsole.log((a + b));\nconsole.log(5);\n",
              "suffixes code");
    RunResult run = runJs(out.code);
    CHECK_STR(run.out, "30\n5\n", "suffixes stdout");
  }

  // Default-constructed string: an initialised empty string.
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\n#include <string>\nint main() { std::string s; s = \"abc\"; std::cout << s.size() << std::endl; return 0; }\n");
    CHECK(out.report.ok);
    CHECK_STR(out.code,
              "let s = \"\";\ns = \"abc\";\nconsole.log(s.length);\n",
              "default-string code");
    RunResult run = runJs(out.code);
    CHECK_STR(run.out, "3\n", "default-string stdout");
  }

  // std::cin: stubbed, with the oracle's unsupported order (the
  // identifier stub is recorded before the operator stub).
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\nint main() { int x; std::cin >> x; std::cout << x << std::endl; return 0; }\n");
    CHECK(!out.report.ok);
    CHECK_STR(out.code,
              "let x;\n(function() { throw new Error(\"IrohRedux: stream operator '>>' outside a cout chain (std::cin is not in the v1 scope)\"); })();\nconsole.log(x);\n",
              "cin code");
    CHECK(out.report.unsupported.size() == 2);
    if (out.report.unsupported.size() == 2) {
      CHECK_STR(out.report.unsupported[0].message,
                "std::cin (input is not in the v1 scope)", "cin unsupported[0]");
      CHECK_STR(out.report.unsupported[1].message,
                "stream operator '>>' outside a cout chain (std::cin is not in the v1 scope)",
                "cin unsupported[1]");
    }
  }

  // Parser error: the graceful fallback (throwing stub program +
  // unsupported entry), exactly as the oracle shapes it.
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\nint main() { int x = ; return 0; }\n");
    CHECK(!out.report.ok);
    CHECK(out.report.unsupported.size() == 1);
    if (out.report.unsupported.size() == 1) {
      CHECK(out.report.unsupported[0].construct == "C++ subset parser");
      CHECK_STR(out.report.unsupported[0].message,
                "could not parse the C++ source: unexpected token ';' in expression",
                "parse-error message");
    }
    CHECK_STR(out.code,
              "throw new Error(\"IrohRedux: could not parse the C++ source: unexpected token ';' in expression\");\n",
              "parse-error code");
    CHECK(out.report.notes.size() == 1);  // static-only note only
  }

  // Tokenizer error: the graceful fallback, exactly like a parser
  // error — the driver constructs the parser inside its try, so an
  // unterminated string no longer escapes as a throw.
  {
    Result out = translate_cpp_to_js(
        "#include <iostream>\nint main() { std::cout << \"oops << std::endl; return 0; }\n");
    CHECK(!out.report.ok);
    CHECK(out.report.unsupported.size() == 1);
    if (out.report.unsupported.size() == 1) {
      CHECK(out.report.unsupported[0].construct == "C++ subset parser");
      CHECK_STR(out.report.unsupported[0].message,
                "could not parse the C++ source: unterminated string literal",
                "tokenizer-error message");
    }
    CHECK_STR(out.code,
              "throw new Error(\"IrohRedux: could not parse the C++ source: unterminated string literal\");\n",
              "tokenizer-error code");
    CHECK(out.report.notes.size() == 1);  // static-only note only
  }

  std::error_code ec;
  std::filesystem::remove_all(g_tmpdir, ec);

  if (g_failures == 0) {
    std::printf("test_translate: all translator checks passed\n");
    return 0;
  }
  std::fprintf(stderr, "test_translate: %d check(s) failed\n", g_failures);
  return 1;
}
