// Behavioural tests for the C++ port of the translator's
// Python -> JavaScript leg (iroh_translate_py.hpp), drawn from the
// JavaScript suite (tests/translate.test.js) and from reference
// outputs produced by the JS implementation itself:
//
//   - The seven checkPyToJs cases from tests/translate.test.js,
//     verbatim: the port's emitted JavaScript must match the JS
//     implementation's emitted text exactly, must run under node
//     with the suite's expected stdout, and the original Python
//     must run under python3 with the same stdout (the suite's
//     "Python original" companion tests).
//   - The suite's report cases: unsupported imports and classes,
//     and the syntax-error throw.
//   - Exact-text probes for shapes the suite exercises only by
//     stdout or not at all (floored %, floor division, default
//     parameters, method mappings, slices, assert/global), with
//     expected text taken from the JS implementation's output.
//
// Open slices were the one deliberate bug-pin in this battery:
// the pre-fix JS oracle emitted `xs.slice(, 2)` for xs[:2] under
// an ok:true report, and the probe pinned that text so a JS-side
// fix would fail loudly here. The fix landed in run 5; the probes
// below now assert the corrected text and run it, mirroring the
// JS regression pins of the same name.
//
// Build & run:  g++ -std=c++17 -Wall -Wextra test_translate_py.cpp -o test_translate_py && ./test_translate_py
// (or `make test` in this directory).

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "iroh_translate_py.hpp"

using iroh::translate::Result;
using iroh::translate::translate_py_to_js;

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

static bool contains(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

// ------------------------------------------------------------------
// Process helpers (the JS suite runs translated code the same way:
// node for JavaScript, python3 for the Python originals).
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

static RunResult runPythonOriginal(const std::string& code) {
  std::string path = writeTemp("prog.py", code);
  return runCapture("python3 " + path + " 2>/dev/null");
}

// ------------------------------------------------------------------
// The JS suite's checkPyToJs, verbatim cases.
// ------------------------------------------------------------------

static void checkPyToJs(const char* name, const std::string& py,
                        const std::string& expectedStdout,
                        const std::string& expectedCode) {
  Result out = translate_py_to_js(py);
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
  RunResult orig = runPythonOriginal(py);
  CHECK(orig.status == 0);
  CHECK_STR(orig.out, expectedStdout, name);
}

static const char* kStaticNote =
    "Static-only leg: there is no tracer for Python, so this translation uses "
    "the source alone — no runtime types, no branch evidence.";

int main() {
  char tmpl[] = "/tmp/iroh_test_translate_py_XXXXXX";
  const char* dir = mkdtemp(tmpl);
  if (!dir) {
    std::fprintf(stderr, "test_translate_py: cannot create temp dir\n");
    return 1;
  }
  g_tmpdir = dir;

  // --- The seven suite cases -------------------------------------
  checkPyToJs(
      "functions and arithmetic",
      "def add(a, b):\n    return a + b\n\nprint(add(2, 3))\n",
      "5\n",
      "function add(a, b) {\n  return (a + b);\n}\nconsole.log(add(2, 3));\n");
  checkPyToJs(
      "range() loop with a sum",
      "s = 0\nfor i in range(1, 6):\n    s += i\nprint(s)\n",
      "15\n",
      "let s = 0;\nfor (let i = 1; i < 6; i += 1) {\n  s += i;\n}\nconsole.log(s);\n");
  checkPyToJs(
      "while loop and if/elif/else",
      "def sign(n):\n    if n > 0:\n        return 1\n    elif n < 0:\n        return -1\n    else:\n        return 0\n\nprint(sign(5))\nprint(sign(-2))\nprint(sign(0))\n",
      "1\n-1\n0\n",
      "function sign(n) {\n  if ((n > 0)) {\n    return 1;\n  } else if ((n < 0)) {\n    return (-1);\n  } else {\n    return 0;\n  }\n}\nconsole.log(sign(5));\nconsole.log(sign((-2)));\nconsole.log(sign(0));\n");
  checkPyToJs(
      "lists and for-over-list",
      "xs = [3, 1, 2]\ns = 0\nfor x in xs:\n    s += x\nprint(s)\nprint(len(xs))\n",
      "6\n3\n",
      "let xs = [3, 1, 2];\nlet s = 0;\nlet x;\nfor (x of xs) {\n  s += x;\n}\nconsole.log(s);\nconsole.log(xs.length);\n");
  checkPyToJs(
      "strings, f-strings and methods",
      "name = \"world\"\nprint(f\"hello {name}\")\nprint(name.upper())\n",
      "hello world\nWORLD\n",
      "let name = \"world\";\nconsole.log(`hello ${name}`);\nconsole.log(name.toUpperCase());\n");
  checkPyToJs(
      "try/except",
      "try:\n    raise Exception(\"boom\")\nexcept Exception as e:\n    print(\"caught\")\n",
      "caught\n",
      "try {\n  throw new Error(\"boom\");\n}\ncatch (e) {\n  console.log(\"caught\");\n}\n");
  checkPyToJs(
      "tuple unpacking",
      "a, b = 1, 2\nprint(a + b)\n",
      "3\n",
      "let [a, b] = [1, 2];\nconsole.log((a + b));\n");

  // Report shape on the first suite case: the static note, the
  // statements clean entry (2 top-level statements), no
  // assumptions, nothing unsupported.
  {
    Result out = translate_py_to_js(
        "def add(a, b):\n    return a + b\n\nprint(add(2, 3))\n");
    CHECK(out.report.from == "python");
    CHECK(out.report.to == "javascript");
    CHECK(out.report.notes.size() == 1);
    if (out.report.notes.size() == 1) {
      CHECK_STR(out.report.notes[0], kStaticNote, "notes[0]");
    }
    CHECK(out.report.clean.size() == 1);
    if (out.report.clean.size() == 1) {
      CHECK(out.report.clean[0].construct == "statements");
      CHECK(out.report.clean[0].count == 2);
      CHECK(out.report.clean[0].detail == "top-level statements translated");
    }
    CHECK(out.report.assumptions.empty());
    CHECK(out.report.unsupported.empty());
  }

  // The range note rides along on the range case.
  {
    Result out = translate_py_to_js(
        "s = 0\nfor i in range(1, 6):\n    s += i\nprint(s)\n");
    CHECK(out.report.notes.size() == 2);
    if (out.report.notes.size() == 2) {
      CHECK_STR(out.report.notes[1],
                "range() loops translate to numeric for loops; Python's range() semantics (half-open, step) are preserved.",
                "range note");
    }
  }

  // --- The suite's report cases ----------------------------------

  // Imports and classes are reported, never silently translated.
  {
    Result out = translate_py_to_js("import math\nprint(math.sqrt(4))\n");
    CHECK(!out.report.ok);
    CHECK(out.report.staticOnly);
    CHECK(out.report.unsupported.size() == 2);
    if (out.report.unsupported.size() == 2) {
      CHECK(out.report.unsupported[0].construct == "Import");
      CHECK(contains(out.report.unsupported[0].message, "import"));
      CHECK(out.report.unsupported[1].construct == "Unsupported");
      CHECK(contains(out.report.unsupported[1].message, ".sqrt"));
    }
    CHECK_STR(out.code,
              "// IrohRedux: import 'math' is not translated (v1 has no imports).\nconsole.log((function() { throw new Error(\"IrohRedux: method .sqrt is not in the v1 scope\"); })());\n",
              "import code");

    Result cls = translate_py_to_js("class A:\n    pass\n");
    CHECK(!cls.report.ok);
    CHECK(cls.report.unsupported.size() == 1);
    if (cls.report.unsupported.size() == 1) {
      CHECK(cls.report.unsupported[0].construct == "ClassDef");
      CHECK(contains(cls.report.unsupported[0].message, "class"));
    }
    CHECK_STR(cls.code,
              "class A { constructor() { throw new Error(\"IrohRedux: class A\"); } }\n",
              "class code");
  }

  // A Python syntax error throws, with the JS message shape.
  {
    bool threw = false;
    try {
      translate_py_to_js("def broken(:\n");
    } catch (const std::runtime_error& e) {
      threw = true;
      CHECK(contains(std::string(e.what()),
                     "Iroh.translate: Python parse failed: "));
      CHECK(contains(std::string(e.what()), "SyntaxError"));
    }
    CHECK(threw);
  }

  // --- Exact-text probes (expected text from the JS oracle) ------

  // Floored % and floor division, all sign combinations.
  checkPyToJs(
      "floored mod and floor division",
      "print(-7 % 3)\nprint(7 % -3)\nprint(7 // 2)\nprint(-7 // 2)\n",
      "2\n-2\n3\n-4\n",
      "console.log((((-7) % 3) + 3) % 3);\nconsole.log(((7 % (-3)) + (-3)) % (-3));\nconsole.log(Math.floor(7 / 2));\nconsole.log(Math.floor((-7) / 2));\n");

  // Default parameters.
  checkPyToJs(
      "default parameters",
      "def greet(name, punct=\"!\"):\n    return \"hi \" + name + punct\n\nprint(greet(\"bo\"))\nprint(greet(\"bo\", \"?\"))\n",
      "hi bo!\nhi bo?\n",
      "function greet(name, punct = \"!\") {\n  return ((\"hi \" + name) + punct);\n}\nconsole.log(greet(\"bo\"));\nconsole.log(greet(\"bo\", \"?\"));\n");

  // Method mappings: append, join (receiver/argument swapped),
  // split, len. (The probe prints scalars only: node and python3
  // format a printed list differently — `[ 'a' ]` vs `['a']` —
  // so a raw list print can never satisfy a shared-stdout check,
  // in the JS suite either; that is a console-formatting
  // difference between the two runtimes, not a translation one.)
  checkPyToJs(
      "method mappings",
      "xs = [1, 2]\nxs.append(3)\nprint(len(xs))\nprint(\",\".join([\"a\", \"b\"]))\nparts = \"a,b,c\".split(\",\")\nprint(parts[1])\nprint(len(parts))\n",
      "3\na,b\nb\n3\n",
      "let xs = [1, 2];\nxs.push(3);\nconsole.log(xs.length);\nconsole.log([\"a\", \"b\"].join(\",\"));\nlet parts = \"a,b,c\".split(\",\");\nconsole.log(parts[1]);\nconsole.log(parts.length);\n");

  // Slices with both bounds, and plain indexing (again via
  // scalars, for the formatting reason above).
  checkPyToJs(
      "slices and indexing",
      "xs = [10, 20, 30, 40]\nys = xs[1:3]\nprint(ys[0])\nprint(ys[1])\nprint(len(ys))\nprint(xs[2])\n",
      "20\n30\n2\n30\n",
      "let xs = [10, 20, 30, 40];\nlet ys = xs.slice(1, 3);\nconsole.log(ys[0]);\nconsole.log(ys[1]);\nconsole.log(ys.length);\nconsole.log(xs[2]);\n");

  // global + assert: the global name gets no `let` inside the
  // function, and assert becomes a throwing if.
  checkPyToJs(
      "global and assert",
      "count = 0\ndef bump():\n    global count\n    count += 1\nbump()\nbump()\nprint(count)\nassert count == 2, \"two\"\nprint(\"ok\")\n",
      "2\nok\n",
      "let count = 0;\nfunction bump() {\n  count += 1;\n}\nbump();\nbump();\nconsole.log(count);\nif (!((count == 2))) throw new Error(\"AssertionError\" + \": \" + \"two\");\nconsole.log(\"ok\");\n");

// Open slices, corrected on the JS side in run 5 and mirrored
// here: slice arguments are emitted per present bound, so the
// emitted text parses and runs. (The pre-fix oracle emitted
// `xs.slice(, 2)` for xs[:2] under an ok:true report; that text
// was pinned here verbatim until the JS fix landed.)
checkPyToJs(
    "open slice, omitted lower bound",
    "xs = [10, 20, 30]\nys = xs[:2]\nprint(ys[0])\nprint(ys[1])\nprint(len(ys))\n",
    "10\n20\n2\n",
    "let xs = [10, 20, 30];\nlet ys = xs.slice(0, 2);\nconsole.log(ys[0]);\nconsole.log(ys[1]);\nconsole.log(ys.length);\n");
checkPyToJs(
    "open slice, omitted upper bound",
    "xs = [10, 20, 30]\nys = xs[1:]\nprint(ys[0])\nprint(ys[1])\nprint(len(ys))\n",
    "20\n30\n2\n",
    "let xs = [10, 20, 30];\nlet ys = xs.slice(1);\nconsole.log(ys[0]);\nconsole.log(ys[1]);\nconsole.log(ys.length);\n");
checkPyToJs(
    "open slice, both bounds omitted",
    "xs = [10, 20, 30]\nys = xs[:]\nprint(len(ys))\nprint(ys[2])\n",
    "3\n30\n",
    "let xs = [10, 20, 30];\nlet ys = xs.slice();\nconsole.log(ys.length);\nconsole.log(ys[2]);\n");
checkPyToJs(
    "open slice, negative lower bound",
    "xs = [10, 20, 30]\nys = xs[-2:]\nprint(ys[0])\nprint(ys[1])\nprint(len(ys))\n",
    "20\n30\n2\n",
    "let xs = [10, 20, 30];\nlet ys = xs.slice((-2));\nconsole.log(ys[0]);\nconsole.log(ys[1]);\nconsole.log(ys.length);\n");

  std::error_code ec;
  std::filesystem::remove_all(g_tmpdir, ec);

  if (g_failures == 0) {
    std::printf("test_translate_py: all translator checks passed\n");
    return 0;
  }
  std::fprintf(stderr, "test_translate_py: %d check(s) failed\n", g_failures);
  return 1;
}
