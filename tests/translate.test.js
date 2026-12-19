// Tests for the 0.8.0 hybrid translation engine: JavaScript ->
// Python / C++ (static + trace evidence), Python -> JavaScript and
// C++ -> JavaScript (static-only). For every covered construct the
// translated program is actually run — Python under python3, C++
// compiled with g++, JavaScript under node — and must produce the
// same output as the original program. The Python and C++ legs are
// skipped (not failed) when their toolchain is absent.
"use strict";

const { test } = require("node:test");
const assert = require("node:assert/strict");
const { spawnSync, execSync } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const Iroh = require("../dist/iroh-node.js");

const CLI = path.join(__dirname, "..", "cli", "iroh.js");

function has(cmd) {
  try {
    execSync("command -v " + cmd, { stdio: "ignore", shell: true });
    return true;
  } catch (e) {
    return false;
  }
}
const HAS_PYTHON = has("python3");
const HAS_GPP = has("g++");

function tmpDir() {
  return fs.mkdtempSync(path.join(os.tmpdir(), "iroh-translate-"));
}
function runNode(code) {
  let dir = tmpDir();
  let file = path.join(dir, "prog.js");
  fs.writeFileSync(file, code);
  let proc = spawnSync(process.execPath, [file], { encoding: "utf8" });
  return { status: proc.status, stdout: proc.stdout, stderr: proc.stderr };
}
// --- D1: a bool in a template literal must not emit an f-string that
// only parses on Python 3.12+ ---------------------------------------
// The old emitter wrote print(f"b={("true" if b else "false")}"),
// nesting the f-string's own delimiter inside a replacement field.
// That is legal only on Python 3.12+ (PEP 701); on 3.9-3.11 it is
// SyntaxError, and the report still said ok with zero unsupported
// entries — a clean-looking scan hiding a dead artifact. The fix
// routes the bool through a __iroh_jsbool(v) helper, so the field
// holds a call, not a quote. The value tests below run on this box
// (Python 3.12), which accepts the old code too, so they do not by
// themselves prove the 3.9 claim. The compat test is the one that
// enforces it — and it is a textual scan, not ast.parse: on Python
// 3.12.3, ast.parse(src, feature_version=(3, 9)) ACCEPTS the old
// buggy output (the 3.12 tokenizer is PEP 701-aware whatever
// feature_version says), so that check would pass the broken build.
// The scan below enforces the actual 3.9-3.11 rule instead: no "
// inside any {...} replacement field of an f"..." string.
function assertFStringFieldsHaveNoDoubleQuotes(code) {
  let i = 0;
  while (i < code.length) {
    let isFString = code[i] === "f" && code[i + 1] === '"' &&
      !(i > 0 && /[A-Za-z0-9_]/.test(code[i - 1]));
    if (!isFString) { i++; continue; }
    let j = i + 2;
    let inField = false;
    let depth = 0;
    while (j < code.length) {
      let c = code[j];
      if (!inField) {
        if (c === "\\") { j += 2; continue; }
        if (c === '"') break; // end of the f-string
        if (c === "{" && code[j + 1] === "{") { j += 2; continue; }
        if (c === "}" && code[j + 1] === "}") { j += 2; continue; }
        if (c === "{") { inField = true; depth = 0; j++; continue; }
        j++;
      } else {
        // Inside a {...} field: any " is illegal before Python 3.12.
        assert.notEqual(c, '"',
          "double quote inside an f-string replacement field — breaks Python < 3.12 (PEP 701): " +
          JSON.stringify(code.slice(i, j + 1)));
        if (c === "(" || c === "[" || c === "{") depth++;
        if (c === ")" || c === "]") depth--;
        if (c === "}") {
          if (depth === 0) { inField = false; j++; continue; }
          depth--;
        }
        j++;
      }
    }
    i = j;
  }
}

function runPython(code) {
  let dir = tmpDir();
  let file = path.join(dir, "prog.py");
  fs.writeFileSync(file, code);
  let proc = spawnSync("python3", [file], { encoding: "utf8" });
  return { status: proc.status, stdout: proc.stdout, stderr: proc.stderr };
}
function runCpp(code) {
  let dir = tmpDir();
  let file = path.join(dir, "prog.cpp");
  let bin = path.join(dir, "prog");
  fs.writeFileSync(file, code);
  let compile = spawnSync("g++", ["-std=c++17", "-o", bin, file], { encoding: "utf8" });
  if (compile.status !== 0) {
    return { status: compile.status, stdout: "", stderr: compile.stderr, compiled: false };
  }
  let proc = spawnSync(bin, [], { encoding: "utf8" });
  return { status: proc.status, stdout: proc.stdout, stderr: proc.stderr, compiled: true };
}

// JS -> Python and JS -> C++ for one program: the translated output
// must match the original JS program's output, in both languages.
function checkBothWays(name, js, expected) {
  test("JS -> Python: " + name, { skip: !HAS_PYTHON }, () => {
    let out = Iroh.translate(js, { to: "python" });
    assert.equal(out.report.ok, true, "report: " + JSON.stringify(out.report.unsupported));
    assert.equal(out.report.staticOnly, false);
    let run = runPython(out.code);
    assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
    assert.equal(run.stdout, expected);
  });
  test("JS -> C++: " + name, { skip: !HAS_GPP }, () => {
    let out = Iroh.translate(js, { to: "cpp" });
    assert.equal(out.report.ok, true, "report: " + JSON.stringify(out.report.unsupported));
    assert.equal(out.report.staticOnly, false);
    let run = runCpp(out.code);
    assert.equal(run.compiled, true, "g++ failed: " + run.stderr + "\ncode:\n" + out.code);
    assert.equal(run.status, 0, "program failed: " + run.stderr);
    assert.equal(run.stdout, expected);
  });
  test("JS original: " + name, () => {
    let run = runNode(js);
    assert.equal(run.status, 0, "original JS failed: " + run.stderr);
    assert.equal(run.stdout, expected);
  });
}

checkBothWays(
  "functions and arithmetic",
  "function add(a, b) { return a + b; } console.log(add(2, 3));",
  "5\n"
);
checkBothWays(
  "for loop with a sum",
  "let s = 0; for (let i = 1; i <= 5; i++) { s += i; } console.log(s);",
  "15\n"
);
checkBothWays(
  "while loop",
  "let i = 0; let s = 0; while (i < 4) { s += i; i++; } console.log(s);",
  "6\n"
);
checkBothWays(
  "if / else if / else",
  "function sign(n) { if (n > 0) { return 1; } else if (n < 0) { return -1; } else { return 0; } } " +
  "console.log(sign(5)); console.log(sign(-2)); console.log(sign(0));",
  "1\n-1\n0\n"
);
checkBothWays(
  "arrays and for-of",
  "let xs = [3, 1, 2]; let s = 0; for (let x of xs) { s += x; } console.log(s); console.log(xs.length);",
  "6\n3\n"
);
// Amendment A6 (2026-11-22): a string literal in a for-of was silently
// divergent on the C++ leg (range-for decays it to a char array and
// walks the NUL terminator too); the fix wraps it in std::string, and
// this round trip is the discriminating test.
checkBothWays(
  "for-of over a string literal (A6)",
  'let t = "x"; for (const c of "hi") { t += c; } console.log(t);',
  "xhi\n"
);
test("for-in over an object stays a loud stub on the Python and C++ legs (A6)", () => {
  let js = "const o = { a: 1, b: 2 };\nlet n = 0;\nfor (const k in o) { n += 1; }\nconsole.log(n);";
  for (let to of ["python", "cpp"]) {
    let out = Iroh.translate(js, { to });
    assert.equal(out.report.ok, false, to);
    assert.ok(out.report.unsupported.some(u => u.construct === "ForInStatement"), to + ": " + JSON.stringify(out.report.unsupported));
  }
});
checkBothWays(
  "strings and concatenation",
  'let name = "world"; console.log("hello " + name);',
  "hello world\n"
);
checkBothWays(
  "multiple console.log arguments",
  "console.log(1, 2, 3);",
  "1 2 3\n"
);
checkBothWays(
  "Math functions",
  "console.log(Math.max(3, 7)); console.log(Math.min(3, 7)); console.log(Math.pow(2, 3)); " +
  "console.log(Math.round(2.5)); console.log(Math.abs(-4)); console.log(Math.floor(3.7));",
  "7\n3\n8\n3\n4\n3\n"
);
checkBothWays(
  "a combined program",
  "function total(xs) { let s = 0; for (let x of xs) { s += x; } return s; } " +
  "let nums = [1, 2, 3, 4]; " +
  "if (total(nums) > 5) { console.log('big'); } else { console.log('small'); } " +
  "console.log(total(nums));",
  "big\n10\n"
);

// --- Report shape -------------------------------------------------------

test("JS -> C++ report cites trace evidence for parameter types", () => {
  let out = Iroh.translate("function add(a, b) { return a + b; } console.log(add(2, 3));", { to: "cpp" });
  assert.equal(out.report.ok, true);
  assert.equal(out.report.from, "javascript");
  assert.equal(out.report.to, "cpp");
  assert.equal(out.report.staticOnly, false);
  assert.ok(out.report.assumptions.length > 0, "expected trace-based assumptions");
  let params = out.report.assumptions.find((a) => a.what.indexOf("parameter types of 'add'") !== -1);
  assert.ok(params, "expected a parameter-type assumption for add");
  assert.match(params.evidence, /FUNCTION_CALL 'add' arguments \[2,3\]/);
  assert.ok(out.report.clean.some((c) => c.construct === "functions"));
  assert.deepEqual(out.report.unsupported, []);
});

test("JS -> Python report lists clean constructs and no assumptions when none were needed", () => {
  let out = Iroh.translate("let s = 0; for (let i = 0; i < 3; i++) { s += i; } console.log(s);", { to: "python" });
  assert.equal(out.report.ok, true);
  assert.deepEqual(out.report.unsupported, []);
  assert.ok(out.report.clean.some((c) => c.construct === "loops"));
  assert.ok(out.report.clean.some((c) => c.construct === "console-output"));
});

// --- 1.0.1 patch: template literals emit concatenation, not f-strings -
// (Fix Spec 3.5 Option 1). On Python before 3.12 an f-string
// replacement field cannot hold a quote, so the old emitter produced
// a SyntaxError on 3.9-3.11 while the report said ok — in 1.0.1 that
// was four cases, not three: the bool case was never fixed here
// (1.1.1 fixed bool only, as D1). The emitted code must contain no
// f-string at all, must run, and must match node's output. (The
// 3.9-3.11 leg of this is covered by the execution-matrix gate,
// tools/check-translate-matrix.sh — the suite only has the local
// python3.)
const TEMPLATE_CASES = [
  ["string literal in a field", 'console.log(`a=${"lit"}`);', "a=lit\n"],
  ["ternary of strings", 'const ok=true;console.log(`a=${ok ? "yes" : "no"}`);', "a=yes\n"],
  ["literal text and a field", 'console.log(`pre${"x"}post`);', "prexpost\n"],
  ["bool (never fixed in 1.0.1 — fixed by this patch)", "const b=true;console.log(`b=${b}`);", "b=true\n"],
  ["double", "console.log(`n=${1e16}`);", "n=10000000000000000\n"],
  ["quote inside a quote", 'console.log(`s=${"a\\"b"}`);', 's=a"b\n'],
  ["int interpolation", "console.log(`n=${41 + 1}`);", "n=42\n"],
];
for (const [name, js, expected] of TEMPLATE_CASES) {
  test("template literal -> Python concatenation: " + name, { skip: !HAS_PYTHON }, () => {
    let out = Iroh.translate(js, { to: "python" });
    assert.equal(out.report.ok, true, "report: " + JSON.stringify(out.report.unsupported));
    assert.ok(!/(^|[^\w])f["']/.test(out.code),
      "emitted code must not use an f-string:\n" + out.code);
    let run = runPython(out.code);
    assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
    assert.equal(run.stdout, expected);
    // The verify block (3.7) already ran the emitted program.
    assert.equal(out.report.verify.attempted, true);
    assert.equal(out.report.verify.ran, true);
    assert.equal(out.report.verify.exit, 0);
  });
}

test("1.0.1 patch: translate report carries a verify block (Fix Spec 3.7)", { skip: !HAS_PYTHON }, () => {
  let out = Iroh.translate('console.log(`a=${"lit"}`);', { to: "python" });
  assert.equal(out.report.ok, true);
  assert.equal(out.report.verify.attempted, true);
  assert.equal(out.report.verify.ran, true);
  assert.equal(out.report.verify.exit, 0);
  assert.match(out.report.verify.interpreter, /^\d+\.\d+\.\d+$/);
  // Other legs record that verification was not attempted — ran: null
  // is not ran: true.
  let cpp = Iroh.translate("console.log(1);", { to: "cpp" });
  assert.equal(cpp.report.verify.attempted, false);
  assert.equal(cpp.report.verify.ran, null);
  assert.ok(cpp.report.verify.reason.length > 0);
  // Opt-out via options.verify: false.
  let off = Iroh.translate("console.log(1);", { to: "python", verify: false });
  assert.equal(off.report.verify.attempted, false);
  assert.equal(off.report.verify.ran, null);
  // ran: false carries the interpreter's stderr verbatim. The probe
  // below is a genuine runtime failure in both languages (calling a
  // number), and the verify block's job is to report it, not hide
  // it. (This probe used to be JS "/" by zero, whose emitted Python
  // raised ZeroDivisionError where JS gives Infinity — that gap is
  // closed, like its "%" twin before it: both now verify clean and
  // print the JS result. See the jsdiv/jsmod sections of this file.)
  let bad = Iroh.translate("let x = 1; x();", { to: "python" });
  assert.equal(bad.report.verify.attempted, true);
  assert.equal(bad.report.verify.ran, false);
  assert.equal(bad.report.verify.exit, 1);
  assert.match(bad.report.verify.stderr, /TypeError/);
  let div = Iroh.translate("console.log(1 / 0);", { to: "python" });
  assert.equal(div.report.verify.attempted, true);
  assert.equal(div.report.verify.ran, true);
  assert.equal(div.report.verify.exit, 0);
  let mod = Iroh.translate("console.log(10 % 0);", { to: "python" });
  assert.equal(mod.report.verify.attempted, true);
  assert.equal(mod.report.verify.ran, true);
  assert.equal(mod.report.verify.exit, 0);
});

test("unsupported constructs are reported, never silently mistranslated", () => {
  let out = Iroh.translate("class A { m() { return 1; } } let a = new A(); console.log(a.m());", { to: "python" });
  assert.equal(out.report.ok, false);
  assert.ok(out.report.unsupported.length > 0);
  assert.ok(out.report.unsupported.some((u) => u.message.indexOf("Class") !== -1));
  // The emitted code raises loudly at the unsupported point.
  let run = runPython(out.code);
  assert.notEqual(run.status, 0);
  assert.match(run.stderr, /NotImplementedError/);

  let outCpp = Iroh.translate("class A { m() { return 1; } } let a = new A(); console.log(a.m());", { to: "cpp" });
  assert.equal(outCpp.report.ok, false);
  assert.ok(outCpp.report.unsupported.length > 0);
});

test("a function never called in the trace needs a type hint for C++", () => {
  let out = Iroh.translate("function add(a, b) { return a + b; }", { to: "cpp" });
  assert.equal(out.report.ok, false);
  assert.ok(out.report.unsupported.some((u) => u.message.indexOf("no type") !== -1));

  let hinted = Iroh.translate("function add(a, b) { return a + b; } console.log(add(2, 3));", {
    to: "cpp",
    types: { functions: { add: { params: ["int", "int"], returns: "int" } } },
  });
  assert.equal(hinted.report.ok, true);
  assert.match(hinted.code, /int add\(int a, int b\)/);
});

test("translate() rejects bad targets and same-language translation", () => {
  assert.throws(() => Iroh.translate("1;", { to: "rust" }), /unknown target/);
  assert.throws(() => Iroh.translate("1;", { to: "javascript" }), /both 'javascript'/);
  // Two-hop via JavaScript: Python -> C++ no longer throws (it went
  // through JavaScript in 1.0.1 part 2); the same-source rule still does.
  assert.equal(Iroh.translate("x = 1", { from: "python", to: "cpp" }).report.from, "python");
  assert.throws(() => Iroh.translate("1;", { from: "ruby", to: "javascript" }), /unknown source/);
});

test("translateAsync mirrors translate for the JS-out legs", async () => {
  let out = await Iroh.translateAsync("function add(a, b) { return a + b; } console.log(add(2, 3));", { to: "python" });
  assert.equal(out.report.ok, true);
  assert.match(out.code, /def add/);
});

// --- Python -> JavaScript (static-only) ---------------------------------

function checkPyToJs(name, py, expected) {
  test("Python -> JS: " + name, () => {
    let out = Iroh.translate(py, { from: "python", to: "javascript" });
    assert.equal(out.report.ok, true, "report: " + JSON.stringify(out.report.unsupported));
    assert.equal(out.report.staticOnly, true);
    let run = runNode(out.code);
    assert.equal(run.status, 0, "translated JS failed: " + run.stderr + "\ncode:\n" + out.code);
    assert.equal(run.stdout, expected);
  });
  test("Python original: " + name, { skip: !HAS_PYTHON }, () => {
    let run = runPython(py);
    assert.equal(run.status, 0, "original Python failed: " + run.stderr);
    assert.equal(run.stdout, expected);
  });
}

checkPyToJs(
  "functions and arithmetic",
  "def add(a, b):\n    return a + b\n\nprint(add(2, 3))\n",
  "5\n"
);
checkPyToJs(
  "range() loop with a sum",
  "s = 0\nfor i in range(1, 6):\n    s += i\nprint(s)\n",
  "15\n"
);
checkPyToJs(
  "while loop and if/elif/else",
  "def sign(n):\n    if n > 0:\n        return 1\n    elif n < 0:\n        return -1\n    else:\n        return 0\n\nprint(sign(5))\nprint(sign(-2))\nprint(sign(0))\n",
  "1\n-1\n0\n"
);
checkPyToJs(
  "lists and for-over-list",
  "xs = [3, 1, 2]\ns = 0\nfor x in xs:\n    s += x\nprint(s)\nprint(len(xs))\n",
  "6\n3\n"
);
checkPyToJs(
  "strings, f-strings and methods",
  "name = \"world\"\nprint(f\"hello {name}\")\nprint(name.upper())\n",
  "hello world\nWORLD\n"
);
checkPyToJs(
  "try/except",
  "try:\n    raise Exception(\"boom\")\nexcept Exception as e:\n    print(\"caught\")\n",
  "caught\n"
);
checkPyToJs(
  "tuple unpacking",
  "a, b = 1, 2\nprint(a + b)\n",
  "3\n"
);

test("Python -> JS reports unsupported imports and classes", () => {
  let imp = Iroh.translate("import math\nprint(math.sqrt(4))\n", { from: "python", to: "javascript" });
  assert.equal(imp.report.ok, false);
  assert.ok(imp.report.unsupported.some((u) => u.message.indexOf("import") !== -1));
  assert.equal(imp.report.staticOnly, true);

  let cls = Iroh.translate("class A:\n    pass\n", { from: "python", to: "javascript" });
  assert.equal(cls.report.ok, false);
  assert.ok(cls.report.unsupported.some((u) => u.message.indexOf("class") !== -1));
});

test("Python -> JS works through translateAsync", async () => {
  let out = await Iroh.translateAsync("def add(a, b):\n    return a + b\n\nprint(add(2, 3))\n", {
    from: "python",
    to: "javascript",
  });
  assert.equal(out.report.ok, true);
  assert.equal(runNode(out.code).stdout, "5\n");
});

test("Python -> JS rejects a syntax error with a clear message", () => {
  assert.throws(
    () => Iroh.translate("def broken(:\n", { from: "python", to: "javascript" }),
    /Python parse failed/
  );
});

// --- C++ -> JavaScript (static-only) ------------------------------------

function checkCppToJs(name, cpp, expected) {
  test("C++ -> JS: " + name, () => {
    let out = Iroh.translate(cpp, { from: "cpp", to: "javascript" });
    assert.equal(out.report.ok, true, "report: " + JSON.stringify(out.report.unsupported));
    assert.equal(out.report.staticOnly, true);
    let run = runNode(out.code);
    assert.equal(run.status, 0, "translated JS failed: " + run.stderr + "\ncode:\n" + out.code);
    assert.equal(run.stdout, expected);
  });
  test("C++ original: " + name, { skip: !HAS_GPP }, () => {
    let run = runCpp(cpp);
    assert.equal(run.compiled, true, "original C++ failed to compile: " + run.stderr);
    assert.equal(run.stdout, expected);
  });
}

checkCppToJs(
  "functions and arithmetic",
  "#include <iostream>\nint add(int a, int b) { return a + b; }\nint main() { std::cout << add(2, 3) << std::endl; return 0; }\n",
  "5\n"
);
checkCppToJs(
  "for loop with a sum",
  "#include <iostream>\nint main() { int s = 0; for (int i = 1; i <= 5; i++) { s += i; } std::cout << s << std::endl; return 0; }\n",
  "15\n"
);
checkCppToJs(
  "while loop and if/else if/else",
  "#include <iostream>\nint sign(int n) { if (n > 0) { return 1; } else if (n < 0) { return -1; } else { return 0; } }\nint main() { std::cout << sign(5) << std::endl; std::cout << sign(-2) << std::endl; std::cout << sign(0) << std::endl; return 0; }\n",
  "1\n-1\n0\n"
);
checkCppToJs(
  "vectors and range-for",
  "#include <iostream>\n#include <vector>\nint main() { std::vector<int> xs = {3, 1, 2}; int s = 0; for (int x : xs) { s += x; } std::cout << s << std::endl; std::cout << xs.size() << std::endl; return 0; }\n",
  "6\n3\n"
);
checkCppToJs(
  "strings and cout chains",
  "#include <iostream>\n#include <string>\nint main() { std::string name = \"world\"; std::cout << \"hello \" << name << std::endl; return 0; }\n",
  "hello world\n"
);
checkCppToJs(
  "std::pow and std::to_string",
  "#include <iostream>\n#include <cmath>\n#include <string>\nint main() { std::cout << std::pow(2, 3) << std::endl; std::cout << std::to_string(42) << std::endl; return 0; }\n",
  "8\n42\n"
);
checkCppToJs(
  "try/catch",
  "#include <iostream>\n#include <stdexcept>\nint main() { try { throw std::runtime_error(\"boom\"); } catch (const std::exception& e) { std::cout << \"caught\" << std::endl; } return 0; }\n",
  "caught\n"
);

test("C++ -> JS reports code outside the subset instead of guessing", () => {
  let out = Iroh.translate("#include <iostream>\nint main() { int* p = new int(3); std::cout << *p << std::endl; return 0; }\n", {
    from: "cpp",
    to: "javascript",
  });
  assert.equal(out.report.ok, false);
  assert.ok(out.report.unsupported.length > 0);
  assert.equal(out.report.staticOnly, true);
});

// --- C++ -> JS regression pins (run-3 fixes) ---------------------------
// Each case below pins behaviour that the C++ port's slice-1 parity
// run found broken in this leg; checkCppToJs also runs the C++
// original under g++, so the expected stdout is C++'s own answer.

checkCppToJs(
  "operator precedence (multiplicative binds tighter than additive)",
  "#include <iostream>\nint main() { std::cout << 1 + 2 * 3 << std::endl; std::cout << 2 * 3 + 4 * 5 << std::endl; std::cout << 10 - 2 * 3 << std::endl; return 0; }\n",
  "7\n26\n4\n"
);
checkCppToJs(
  "cout chain with an additive argument",
  "#include <iostream>\n#include <vector>\nint main() { std::vector<int> xs = {10, 32}; std::cout << xs[0] + xs[1] << std::endl; return 0; }\n",
  "42\n"
);
checkCppToJs(
  "substr takes a position and a length",
  "#include <iostream>\n#include <string>\nint main() { std::string s = \"hello\"; std::cout << s.substr(1, 3) << std::endl; return 0; }\n",
  "ell\n"
);
checkCppToJs(
  "default-constructed vector starts empty",
  "#include <iostream>\n#include <vector>\nint main() { std::vector<int> xs; xs.push_back(7); xs.push_back(8); std::cout << xs.size() << std::endl; return 0; }\n",
  "2\n"
);
checkCppToJs(
  "integer suffixes are dropped, not NaN",
  "#include <iostream>\nint main() { unsigned int a = 10u; long b = 20L; std::cout << a + b << std::endl; std::cout << 5ull << std::endl; return 0; }\n",
  "30\n5\n"
);

test("C++ -> JS tokenizer failures take the graceful fallback, not a throw", () => {
  let out = Iroh.translate("#include <iostream>\nint main() { std::string s = \"oops; return 0; }\n", {
    from: "cpp",
    to: "javascript",
  });
  assert.equal(out.report.ok, false);
  assert.ok(out.report.unsupported.length > 0);
  assert.match(out.code, /could not parse the C\+\+ source: unterminated string literal/);
  assert.equal(out.report.staticOnly, true);

  let comment = Iroh.translate("int main() { /* never closed\n return 0; }\n", {
    from: "cpp",
    to: "javascript",
  });
  assert.equal(comment.report.ok, false);
  assert.match(comment.code, /unterminated block comment/);
});

// --- CLI --translate ------------------------------------------------------

function runCli(code, args) {
  let proc = spawnSync(process.execPath, [CLI, ...(args || [])], {
    input: code,
    encoding: "utf8",
  });
  let lines = proc.stdout
    .split("\n")
    .filter(Boolean)
    .map((line) => JSON.parse(line));
  return { proc, lines };
}

test("CLI --translate javascript->python prints one translation line, exit 0", () => {
  let { proc, lines } = runCli("function add(a, b) { return a + b; } console.log(add(2, 3));", ["--translate", "python"]);
  assert.equal(proc.status, 0);
  assert.equal(lines.length, 1);
  assert.equal(lines[0].type, "translation");
  assert.equal(lines[0].from, "javascript");
  assert.equal(lines[0].to, "python");
  assert.match(lines[0].code, /def add/);
  assert.equal(lines[0].report.ok, true);
});

test("CLI --translate exits 1 when the report lists unsupported constructs", () => {
  let { proc, lines } = runCli("class A { m() { return 1; } }", ["--translate", "python"]);
  assert.equal(proc.status, 1);
  assert.equal(lines[0].type, "translation");
  assert.equal(lines[0].report.ok, false);
  assert.ok(lines[0].report.unsupported.length > 0);
});

test("CLI --translate infers --from from a .py file", () => {
  let dir = tmpDir();
  let file = path.join(dir, "prog.py");
  fs.writeFileSync(file, "def add(a, b):\n    return a + b\n\nprint(add(2, 3))\n");
  let proc = spawnSync(process.execPath, [CLI, file, "--translate", "javascript"], { encoding: "utf8" });
  assert.equal(proc.status, 0);
  let lines = proc.stdout.split("\n").filter(Boolean).map((l) => JSON.parse(l));
  assert.equal(lines[0].from, "python");
  assert.equal(lines[0].to, "javascript");
  assert.match(lines[0].code, /function add/);
});

// --- 1.0.1 fixes: remainder, number formatting, string conversion,
// and cross-call type consistency -------------------------------------

checkBothWays(
  "remainder with negative operands (JS % semantics)",
  "console.log(-5 % 3); console.log(5 % -3); console.log(5 % 3); console.log(-5.5 % 2);",
  "-2\n2\n2\n-1.5\n"
);

checkBothWays(
  "string + double concatenation",
  'console.log("x" + 1.5); console.log("y" + 0.1);',
  "x1.5\ny0.1\n"
);

checkBothWays(
  "string + boolean concatenation",
  'console.log("b" + true); console.log("c" + false);',
  "btrue\ncfalse\n"
);

checkBothWays(
  "number formatting matches JS (no early exponential, no padded exponent)",
  "console.log(10000000000000000); console.log(1000000000000000000000); console.log(0.0000001); console.log(0.000001); console.log(0.1 + 0.2);",
  "10000000000000000\n1e+21\n1e-7\n0.000001\n0.30000000000000004\n"
);

checkBothWays(
  "String() of a double and a boolean",
  "console.log(String(1.5)); console.log(String(true)); console.log(String(1000000000000000000000));",
  "1.5\ntrue\n1e+21\n"
);

checkBothWays(
  "template literal interpolating a double and a boolean",
  "console.log(`v=${1.5} b=${true}`);",
  "v=1.5 b=true\n"
);

// --- D1: a bool in a template literal must not emit an f-string that
// only parses on Python 3.12+ ---------------------------------------
// The old emitter wrote print(f"b={("true" if b else "false")}"),
// nesting the f-string's own delimiter inside a replacement field.
// That is legal only on Python 3.12+ (PEP 701); on 3.9-3.11 it is
// SyntaxError, and the report still said ok with zero unsupported
// entries — a clean-looking scan hiding a dead artifact. The fix
// routes the bool through a __iroh_jsbool(v) helper, so the field
// holds a call, not a quote. The value tests below run on this box
// (Python 3.12), which accepts the old code too, so they do not by
// themselves prove the 3.9 claim. The compat test is the one that
// enforces it — and it is a textual scan, not ast.parse: on Python
// 3.12.3, ast.parse(src, feature_version=(3, 9)) ACCEPTS the old
// buggy output (the 3.12 tokenizer is PEP 701-aware whatever
// feature_version says), so that check would pass the broken build.
// The scan below enforces the actual 3.9-3.11 rule instead: no "
// inside any {...} replacement field of an f"..." string.
function assertFStringFieldsHaveNoDoubleQuotes(code) {
  let i = 0;
  while (i < code.length) {
    let isFString = code[i] === "f" && code[i + 1] === '"' &&
      !(i > 0 && /[A-Za-z0-9_]/.test(code[i - 1]));
    if (!isFString) { i++; continue; }
    let j = i + 2;
    let inField = false;
    let depth = 0;
    while (j < code.length) {
      let c = code[j];
      if (!inField) {
        if (c === "\\") { j += 2; continue; }
        if (c === '"') break; // end of the f-string
        if (c === "{" && code[j + 1] === "{") { j += 2; continue; }
        if (c === "}" && code[j + 1] === "}") { j += 2; continue; }
        if (c === "{") { inField = true; depth = 0; j++; continue; }
        j++;
      } else {
        // Inside a {...} field: any " is illegal before Python 3.12.
        assert.notEqual(c, '"',
          "double quote inside an f-string replacement field — breaks Python < 3.12 (PEP 701): " +
          JSON.stringify(code.slice(i, j + 1)));
        if (c === "(" || c === "[" || c === "{") depth++;
        if (c === ")" || c === "]") depth--;
        if (c === "}") {
          if (depth === 0) { inField = false; j++; continue; }
          depth--;
        }
        j++;
      }
    }
    i = j;
  }
}

test("D1: template literal bool runs and prints true/false (value)", { skip: !HAS_PYTHON }, () => {
  for (let [js, expected] of [
    ["const b = true; console.log(`b=${b}`);", "b=true\n"],
    ["const b = false; console.log(`b=${b}`);", "b=false\n"],
    ["console.log(`v=${1.5} b=${true}`);", "v=1.5 b=true\n"],
  ]) {
    let out = Iroh.translate(js, { to: "python" });
    assert.equal(out.report.ok, true, "report: " + JSON.stringify(out.report.unsupported));
    let run = runPython(out.code);
    assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
    assert.equal(run.stdout, expected);
  }
});

test("D1: template literal bool emits no double quote inside an f-string field (3.9 compat)", () => {
  for (let js of [
    "const b = true; console.log(`b=${b}`);",
    "const b = false; console.log(`b=${b}`);",
    "console.log(`v=${1.5} b=${true}`);",
  ]) {
    let out = Iroh.translate(js, { to: "python" });
    assert.equal(out.report.ok, true, "report: " + JSON.stringify(out.report.unsupported));
    assert.match(out.code, /__iroh_jsbool\(/);
    assertFStringFieldsHaveNoDoubleQuotes(out.code);
  }
});

test("D1: bool string concat and String(bool) stay 3.9-safe (no f-string quotes)", { skip: !HAS_PYTHON }, () => {
  for (let [js, expected] of [
    ['let b = true; console.log("x=" + b);', "x=true\n"],
    ["console.log(String(true));", "true\n"],
    ["console.log(String(false));", "false\n"],
  ]) {
    let out = Iroh.translate(js, { to: "python" });
    assert.equal(out.report.ok, true, "report: " + JSON.stringify(out.report.unsupported));
    // These emit a standalone ternary, not an f-string field, so they
    // are legal on 3.9+ as written — but the scan still applies, in
    // case a future change nests one inside an f-string.
    assertFStringFieldsHaveNoDoubleQuotes(out.code);
    let run = runPython(out.code);
    assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
    assert.equal(run.stdout, expected);
  }
});

checkPyToJs(
  "remainder is floored (Python % semantics)",
  "print(-5 % 3)\nprint(5 % -3)\nprint(5 % 3)\nprint(-5.5 % 2)\n",
  "1\n-1\n2\n0.5\n"
);

// Open slices: an omitted bound must not leave a hole in the emitted
// argument list. xs[:2] used to emit `xs.slice(, 2)` — text node
// cannot parse — while the report still said ok:true; xs[1:] emitted
// a trailing `, )`. Each case prints scalars only (a raw list print
// formats differently under node and python3).
checkPyToJs(
  "open slice, omitted lower bound",
  "xs = [10, 20, 30]\nys = xs[:2]\nprint(ys[0])\nprint(ys[1])\nprint(len(ys))\n",
  "10\n20\n2\n"
);

checkPyToJs(
  "open slice, omitted upper bound",
  "xs = [10, 20, 30]\nys = xs[1:]\nprint(ys[0])\nprint(ys[1])\nprint(len(ys))\n",
  "20\n30\n2\n"
);

checkPyToJs(
  "open slice, both bounds omitted",
  "xs = [10, 20, 30]\nys = xs[:]\nprint(len(ys))\nprint(ys[2])\n",
  "3\n30\n"
);

checkPyToJs(
  "open slice, negative lower bound",
  "xs = [10, 20, 30]\nys = xs[-2:]\nprint(ys[0])\nprint(ys[1])\nprint(len(ys))\n",
  "20\n30\n2\n"
);

test("C++ refuses a function called with conflicting argument types", () => {
  let out = Iroh.translate(
    'function f(a) { return a; } console.log(f(1)); console.log(f("a"));',
    { to: "cpp" }
  );
  assert.equal(out.report.ok, false);
  assert.match(out.report.unsupported[0].message, /conflicting types/);
  assert.match(out.report.unsupported[0].message, /cannot override trace evidence/);
});

test("C++ accepts a function called with consistent types across calls", () => {
  let out = Iroh.translate(
    "function f(a) { return a; } console.log(f(1)); console.log(f(2));",
    { to: "cpp" }
  );
  assert.equal(out.report.ok, true);
  assert.match(out.report.assumptions[0].what, /verified consistent across 2 calls/);
});

test("C++ refuses a function whose return type differs across calls", () => {
  let out = Iroh.translate(
    'function f(a) { if (a) { return 1; } return "s"; } console.log(f(true)); console.log(f(false));',
    { to: "cpp" }
  );
  assert.equal(out.report.ok, false);
  assert.match(out.report.unsupported[0].message, /differs across calls/);
});

test("JS -> C++ emits <cmath> exactly once when Math and number printing combine", () => {
  // A program that both uses Math (needs.cmath) and prints a Number
  // (needs.jsnum, whose helper also needs <cmath>) used to get the
  // include twice. Duplicate includes are harmless in C++, but the
  // emitted header should still say it once.
  let r = Iroh.translate("let x = Math.sqrt(2); console.log(x); console.log(1.5);", { to: "cpp" });
  assert.equal(r.report.ok, true);
  assert.equal((r.code.match(/#include <cmath>/g) || []).length, 1);
});

test("process.exit translates as program end: sys.exit in Python, std::exit in C++, END in BASIC", () => {
  let js = "let x = 1;\nconsole.log(x);\nprocess.exit(0);";
  let py = Iroh.translate(js, { to: "python" });
  assert.equal(py.report.ok, true);
  assert.match(py.code, /import sys/);
  assert.match(py.code, /sys\.exit\(0\)/);
  let cpp = Iroh.translate(js, { to: "cpp" });
  assert.equal(cpp.report.ok, true);
  assert.match(cpp.code, /#include <cstdlib>/);
  assert.match(cpp.code, /std::exit\(0\)/);
  let bas = Iroh.translate(js, { to: "basic" });
  assert.equal(bas.report.ok, true);
  assert.ok(bas.code.split("\n").includes("END"));
  // The evidence trace runs the program in-process and keeps the
  // evidence gathered before the exit: the call's types still come
  // from the trace, not from static inference.
  let typed = Iroh.translate("function add(a, b) { return a + b; }\nconsole.log(add(2, 3));\nprocess.exit(0);", { to: "cpp" });
  assert.equal(typed.report.ok, true);
  assert.match(typed.code, /int add\(int a, int b\)/);
  assert.ok(typed.report.assumptions.some((a) => a.what.includes("taken from the trace")));
});

test("translate() with evidence 'none' never runs the program (static-only)", () => {
  global.__iroh_evidence_probe = 0;
  let code = "global.__iroh_evidence_probe = (global.__iroh_evidence_probe || 0) + 1; function add(a, b) { return a + b; } add(2, 3);";
  let traced = Iroh.translate(code, { to: "python" });
  assert.equal(global.__iroh_evidence_probe, 1, "the default evidence run executes the program once");
  assert.ok(traced.code.indexOf("def add") !== -1);
  global.__iroh_evidence_probe = 0;
  let staticOnly = Iroh.translate(code, { to: "python", evidence: "none" });
  assert.equal(global.__iroh_evidence_probe, 0, "evidence 'none' must not execute the program");
  assert.ok(staticOnly.code.indexOf("def add") !== -1, "it still translates");
  assert.ok(
    staticOnly.report.notes.some((n) => n.indexOf("evidence skipped") !== -1 && n.indexOf("options.evidence: 'none'") !== -1),
    "the report says the evidence was skipped by request"
  );
  delete global.__iroh_evidence_probe;
});

test("translate() with a bad evidence value throws a clear error", () => {
  assert.throws(
    () => Iroh.translate("function add(a, b) { return a + b; }", { to: "python", evidence: "sometimes" }),
    /options\.evidence must be 'trace' or 'none'/
  );
});

test("translateAsync() with evidence 'none' never runs the program", async () => {
  global.__iroh_evidence_probe = 0;
  let code = "global.__iroh_evidence_probe = (global.__iroh_evidence_probe || 0) + 1; function add(a, b) { return a + b; } add(2, 3);";
  let out = await Iroh.translateAsync(code, { to: "python", evidence: "none" });
  assert.equal(global.__iroh_evidence_probe, 0);
  assert.ok(out.code.indexOf("def add") !== -1);
  delete global.__iroh_evidence_probe;
});

// Amendment A10 (2026-11-22): value parity for JS "/" and && / || on the
// Python leg. Every case compares the emitted Python's real output with
// the JavaScript source's real output (node), byte for byte.
test("A10: && / || print their operand value, not a forced bool", { skip: !HAS_PYTHON }, () => {
  for (let js of [
    "let a = 1, b = 0; console.log(a && b); console.log(b || a);",
    'let a = 1, b = 0; console.log(`x=${a && b}`); console.log(`y=${b || a}`);',
    'let a = 1, b = 0; let s = "v=" + (a && b); console.log(s);',
    'console.log("" || "b"); console.log(0 && "a");',
  ]) {
    let out = Iroh.translate(js, { to: "python" });
    assert.equal(out.report.ok, true, "report: " + JSON.stringify(out.report.unsupported));
    assertFStringFieldsHaveNoDoubleQuotes(out.code);
    let run = runPython(out.code);
    assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
    let jsRun = runNode(js);
    assert.equal(run.stdout, jsRun.stdout, "divergence for " + JSON.stringify(js));
  }
});

test("A10: real booleans still print true/false (old class byte-stable)", { skip: !HAS_PYTHON }, () => {
  for (let [js, expected] of [
    ["console.log(3 > 2); console.log(2 < 1);", "true\nfalse\n"],
    ["console.log(1 < 2 && 2 < 3);", "true\n"],
    ["const b = true; console.log(`b=${b}`);", "b=true\n"],
  ]) {
    let out = Iroh.translate(js, { to: "python" });
    assert.equal(out.report.ok, true);
    let run = runPython(out.code);
    assert.equal(run.status, 0, "python failed: " + run.stderr);
    assert.equal(run.stdout, expected);
  }
});

test("A10: '/' keeps the VALUE JS-shaped: 6/2 prints 3, stays int downstream", { skip: !HAS_PYTHON }, () => {
  for (let js of [
    "console.log(6 / 2); console.log(7 / 2); console.log(1 / 3);",
    "let f = 6 / 2; console.log(f); console.log(f * 2);",
    'console.log("v=" + (6 / 2)); console.log(`t=${8 / 4}`);',
    "console.log(1e20 / 1e2); console.log(1e16 / 1); console.log(1e22 / 10);",
    "console.log(-6 / 2); console.log(0 / 5);",
  ]) {
    let out = Iroh.translate(js, { to: "python" });
    assert.equal(out.report.ok, true, "report: " + JSON.stringify(out.report.unsupported));
    assertFStringFieldsHaveNoDoubleQuotes(out.code);
    let run = runPython(out.code);
    assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
    let jsRun = runNode(js);
    assert.equal(run.stdout, jsRun.stdout, "divergence for " + JSON.stringify(js));
  }
});

test("A10: '/' emits the value-level __iroh_jsdiv helper (emit-shape)", () => {
  let out = Iroh.translate("let f = 6 / 2; console.log(f * 2);", { to: "python" });
  assert.equal(out.report.ok, true);
  assert.match(out.code, /__iroh_jsdiv\(/);
  assert.match(out.code, /def __iroh_jsdiv\(a, b\):/);
  // the helper body never names the exception it avoids: a zero
  // divisor is manufactured into +-Infinity / NaN, not raised
  assert.ok(out.code.indexOf("ZeroDivisionError") === -1);
});

test("A10: the C++ leg is untouched by the jsdiv groundwork", () => {
  for (let js of [
    "console.log(6 / 2);",
    "let a = 1, b = 0; console.log(a && b);",
  ]) {
    let out = Iroh.translate(js, { to: "cpp" });
    assert.equal(out.code.indexOf("__iroh_jsdiv"), -1, "cpp emission must not carry jsdiv");
  }
  // The logical-operator program must still render its bool value
  // as a ternary on the C++ leg. (This used to be keyed on the whole
  // file containing "&&", but since the 2026-12-15 division fix a
  // "/" program legitimately pulls in __iroh_jsnum, whose body has
  // an "&&" of its own — so the assertion now targets the program
  // that actually has a logical operator.)
  let logical = Iroh.translate("let a = 1, b = 0; console.log(a && b);", { to: "cpp" });
  assert.match(logical.code, /\? "true" : "false"/);
});

// A10 fix-up: the CI property caught the helper body rendering
// isinstance()/float() into back-translated JavaScript (undefined at
// trace time). The body now uses only back-translatable tokens, and
// this test holds the exact counterexample shape the shrunk property
// found (division by a non-zero literal, round-tripped) plus the inf
// edge the old body would have made a Python OverflowError.
test("A10: __iroh_jsdiv back-translates (round-trip) and survives inf", { skip: !HAS_PYTHON }, () => {
  // The CI counterexample: ((a + 0) / 1), samples straight from the property.
  let fnSrc = "function f(a, b) { return ((a + 0) / 1); }";
  let py = Iroh.translate(fnSrc, { to: "python" });
  assert.equal(py.report.ok, true, JSON.stringify(py.report.unsupported));
  // every token in the helper def must be one the Python leg can lower back
  assert.ok(py.code.indexOf("isinstance") === -1, "helper body must not use isinstance");
  assert.ok(py.code.indexOf("float(") === -1, "helper body must not call float()");
  let back = Iroh.translate(py.code, { from: "python", to: "javascript" });
  assert.equal(back.report.ok, true, JSON.stringify(back.report.unsupported));
  for (let [a, b] of [[2, 3], [-1, 4], [0, 5]]) {
    let orig = Iroh.trace(fnSrc + " f(" + a + ", " + b + ");").result;
    let rt = Iroh.trace(back.code + " f(" + a + ", " + b + ");").result;
    assert.equal(rt, orig, "round-trip differs on f(" + a + ", " + b + ")");
  }
  // inf: 1e308 / 1e-308 overflows the quotient; JS prints Infinity and
  // the helper must return the float (int(inf) is a Python OverflowError),
  // so the boundary formats through __iroh_jsnum, not a crash.
  for (let js of [
    "console.log(1e308 / 1e-308);",
    "let x = 1e308 / 1e-308; console.log(x / x);",
  ]) {
    let out = Iroh.translate(js, { to: "python" });
    assert.equal(out.report.ok, true);
    let run = runPython(out.code);
    assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
    let jsRun = runNode(js);
    assert.equal(run.stdout, jsRun.stdout, "divergence for " + JSON.stringify(js));
  }
});

// --- Silent-mistranslation cluster (fixed 2026-12-15): computed "/"
// on the C++ leg, Python -> JS "%" parentheses, __iroh_jsmod
// precision and zero divisor -----------------------------------------
// Four defects, one shape: the translation reported ok while the
// emitted program computed a different value than the source.
// (1) C++: 1 / 3 emitted as integer division (printed 0, JS prints
// 0.3333333333333333). (2) Python -> JS: the Mod case was the one
// BinOp case without outer parentheses, so 2 ** (10 % 3) regrouped
// and evaluated to 1 where Python gives 2. (3) __iroh_jsmod computed
// a - int(a / b) * b through a FLOAT division, so past 2**53 the
// "remainder" was garbage (10**20 % 3 gave 4096; JS gives 1).
// (4) __iroh_jsmod(5, 0) raised ZeroDivisionError; JS gives NaN.
// The C++ assertions below stay inside int64 range on purpose: the
// C++ leg's bare-digit emission of integer-valued literals past
// int64 was a separate defect at the time — fixed later the same
// day (see the triage section at the end of this file).

checkBothWays(
  "computed division is floating division, not integer division",
  "console.log(1 / 3); console.log(10 / 4); console.log(6 / 2); console.log(7 / 2);",
  "0.3333333333333333\n2.5\n3\n3.5\n"
);

checkBothWays(
  "a division result stays a double downstream",
  "let x = 1 / 3; console.log(x); console.log(x * 3); let y = 10 / 4; console.log(y + 1); console.log((7 / 2) % 2);",
  "0.3333333333333333\n1\n3.5\n1.5\n"
);

checkBothWays(
  "division inside functions (fractional and integral returns)",
  "function f(a, b) { return a / b; } console.log(f(1, 3)); console.log(f(10, 4));",
  "0.3333333333333333\n2.5\n"
);

test("C++ '/' widens an int quotient, and only an int quotient (emit-shape)", () => {
  let widened = Iroh.translate("console.log(1 / 3);", { to: "cpp" });
  assert.equal(widened.report.ok, true);
  assert.match(widened.code, /double\(1\) \/ 3/);
  assert.ok(widened.code.indexOf("std::cout << 1 / 3") === -1, "the raw integer division must not survive");
  // A double operand already promotes natively — no cast is added.
  let native = Iroh.translate("console.log(1.5 / 3); console.log(1 / 0.5);", { to: "cpp" });
  assert.equal(native.report.ok, true);
  assert.ok(native.code.indexOf("double(") === -1, "double operands must stay native:\n" + native.code);
});

checkPyToJs(
  "modulo keeps its grouping in tight slots",
  "print(2 ** (10 % 3))\nprint((10 % 3) ** 2)\nprint(-(10 % 3))\n",
  "2\n1\n-1\n"
);

test("Python -> JS: the Mod emission is fully parenthesized (emit-shape)", () => {
  let out = Iroh.translate("print(2 ** (10 % 3))\n", { from: "python", to: "javascript" });
  assert.equal(out.report.ok, true);
  assert.ok(out.code.indexOf("(((10 % 3) + 3) % 3)") !== -1, "Mod result must carry its outer parentheses:\n" + out.code);
});

test("jsmod: the Python % helper is exact at magnitudes past 2**53", { skip: !HAS_PYTHON }, () => {
  for (let js of [
    "console.log(100000000000000000000 % 3); console.log(-100000000000000000000 % 3); console.log(100000000000000000000 % 7);",
    "console.log(9007199254740991 % 97); console.log(-9007199254740991 % 97);",
    "console.log(5 % (1e308 * 10)); console.log(-5 % (1e308 * 10)); console.log(5 % (-1e308 * 10)); console.log((1e308 * 10) % 3);",
  ]) {
    let out = Iroh.translate(js, { to: "python" });
    assert.equal(out.report.ok, true, "report: " + JSON.stringify(out.report.unsupported));
    let run = runPython(out.code);
    assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
    let jsRun = runNode(js);
    assert.equal(run.stdout, jsRun.stdout, "divergence for " + JSON.stringify(js));
  }
});

test("jsmod: a zero divisor yields NaN, matching JS — no ZeroDivisionError", { skip: !HAS_PYTHON }, () => {
  for (let js of [
    "console.log(10 % 0);",
    "console.log(-5 % 0); console.log(0 % 0); console.log(5.5 % 0);",
  ]) {
    let out = Iroh.translate(js, { to: "python" });
    assert.equal(out.report.ok, true, "report: " + JSON.stringify(out.report.unsupported));
    assert.equal(out.report.verify.ran, true, "the emitted Python must now run clean");
    let run = runPython(out.code);
    assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
    let jsRun = runNode(js);
    assert.equal(run.stdout, jsRun.stdout, "divergence for " + JSON.stringify(js));
    assert.equal(run.stdout.indexOf("NaN"), 0);
  }
});

// The helper body must stay within the back-translatable token set
// (the A10 jsdiv discipline): the round trip below lowers it back to
// a working JS function, NaN manufacture included.
test("jsmod: the helper back-translates (round-trip) and keeps JS semantics", { skip: !HAS_PYTHON }, () => {
  let fnSrc = "function f(a, b) { return a % b; }";
  let py = Iroh.translate(fnSrc, { to: "python" });
  assert.equal(py.report.ok, true, JSON.stringify(py.report.unsupported));
  assert.ok(py.code.indexOf("isinstance") === -1, "helper body must not use isinstance");
  let defBlock = py.code.split("\n\n").find((b) => b.indexOf("def __iroh_jsmod") === 0);
  assert.ok(defBlock, "expected the __iroh_jsmod def in:\n" + py.code);
  assert.ok(defBlock.indexOf("float(") === -1, "helper body must not call float():\n" + defBlock);
  let back = Iroh.translate(py.code, { from: "python", to: "javascript" });
  assert.equal(back.report.ok, true, JSON.stringify(back.report.unsupported));
  for (let [a, b] of [[5, 3], [-5, 3], [5, -3], [-5.5, 2], [100000000000000000000, 3]]) {
    let orig = Iroh.trace(fnSrc + " f(" + a + ", " + b + ");").result;
    let rt = Iroh.trace(back.code + " f(" + a + ", " + b + ");").result;
    assert.equal(rt, orig, "round-trip differs on f(" + a + ", " + b + ")");
  }
  let nan = Iroh.trace(back.code + " f(7, 0);").result;
  assert.ok(Number.isNaN(nan), "round-tripped f(7, 0) must be NaN, got " + nan);
});

// --- Triage fixes (2026-12-15): return-conflict refusals and
// past-int64 literals ----------------------------------------------
// (5) A return-type conflict that reaches the signature through a
// VARIABLE (`let r = a ? 1 : "s"; return r;`) was never refused:
// the static walk saw one uniform `return r;`, inferred the first
// call's type for r, and emitted `int f(...)` with report.ok. The
// trace returnsConflict now refuses before the walk runs.
// (6) A returns hint bypassed the same refusal (the conflict check
// sat inside the no-hint branch) — contradicting the rule that
// hints fill gaps but never override trace evidence.
// (8) The refusal message advised splitting "into one per argument
// type" — parameter advice pasted onto a return conflict.
// (13) Integer-valued literals past int64 were emitted as bare
// digit strings in C++ and wrapped silently (1e20 printed as
// 77662796314522420 downstream); they now emit in exponential
// double form.

test("a return-type conflict through a variable is refused, like the direct case", () => {
  let out = Iroh.translate(
    'function f(a) { let r = a ? 1 : "s"; return r; } f(true); f(false);',
    { to: "cpp" }
  );
  assert.equal(out.report.ok, false);
  assert.equal(out.report.unsupported.length, 1);
  assert.match(out.report.unsupported[0].message, /return type of 'f' differs across calls/);
  assert.match(out.report.unsupported[0].message, /one per return type/);
});

test("a returns hint does not override a trace return conflict", () => {
  let src = 'function g(a) { return a > 0 ? 1 : "s"; } g(1); g(-1);';
  let plain = Iroh.translate(src, { to: "cpp" });
  assert.equal(plain.report.ok, false);
  let hinted = Iroh.translate(src, {
    to: "cpp",
    types: { functions: { g: { returns: "int" } } },
  });
  assert.equal(hinted.report.ok, false);
  assert.match(hinted.report.unsupported[0].message, /return type of 'g' differs across calls/);
  assert.match(hinted.report.unsupported[0].message, /a type hint cannot override trace evidence/);
});

test("a returns hint still fills a genuine gap (no trace conflict)", () => {
  // Never called in the trace: no evidence to override, so the hint
  // supplies the return type as documented.
  let out = Iroh.translate("function h(a) { return a + 1; }", {
    to: "cpp",
    types: { functions: { h: { returns: "int", params: ["int"] } } },
  });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /int h\(int a\)/);
});

checkBothWays(
  "integer-valued literals past int64 keep their exact value in C++",
  "console.log(1e20 / 1e2); console.log(100000000000000000000 % 3); console.log(1e20);",
  "1000000000000000000\n1\n100000000000000000000\n"
);

test("past-int64 literals emit in exponential form, not bare digits", () => {
  let out = Iroh.translate("console.log(1e20);", { to: "cpp" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.ok(out.code.indexOf("100000000000000000000") === -1, "bare digit string must not appear:\n" + out.code);
  assert.match(out.code, /1e\+20/);
  // Inside int64 range the digit form stays.
  let small = Iroh.translate("console.log(1000000);", { to: "cpp" });
  assert.match(small.code, /1000000/);
});

// --- Follow-up 5 (2026-12-15): the last flagged defects ----------
// (1) A PARAMS hint masked a params conflict exactly the way a
// returns hint masked a return conflict before Follow-up 4 item
// 6: the hints seeding overwrites the ctx entry's paramsFrom
// with "hint", and cppSignature's conflict refusal was gated on
// paramsFrom === "trace". The refusal is now hoisted above the
// parameter loop, gated only on the recorded conflict.
// (3) __iroh_jsdiv raised ZeroDivisionError on a zero divisor
// where JS gives +-Infinity / NaN — the "/" twin of the jsmod gap
// closed in Follow-up 3, and like that fix it reverses a
// documented decision (the verify-block test asserted the raise
// as the standing gap). The helper now manufactures the JS
// result from an overflow, in back-translatable tokens only.
// (4) C++ integer % by zero crashed the emitted program
// (SIGFPE) with report.ok true. A non-literal divisor now routes
// through std::fmod (NaN on zero, exact otherwise); a provably
// nonzero literal divisor keeps the native operator. %= splits
// by target type: a double target takes the fmod rewrite (native
// %= never compiled there), an int target with a possibly-zero
// divisor refuses (NaN cannot be stored in an int).
// (6) A function-mediated % NaN printed as Python's "nan" on the
// Python leg: the call site is typed "int" by the FIRST call's
// trace evidence, so the print boundary skipped __iroh_jsnum.
// Int-typed expressions containing a user call now format by
// value at every Python string boundary.

test("a params hint does not override a trace params conflict", () => {
  let src = 'function f(a) { return 1; } f(1); f("s"); f(true);';
  let plain = Iroh.translate(src, { to: "cpp" });
  assert.equal(plain.report.ok, false);
  let hinted = Iroh.translate(src, {
    to: "cpp",
    types: { functions: { f: { params: ["int"] } } },
  });
  assert.equal(hinted.report.ok, false);
  assert.match(hinted.report.unsupported[0].message, /parameter 'a' of 'f' was called with conflicting types/);
  assert.match(hinted.report.unsupported[0].message, /a type hint cannot override trace evidence/);
});

test("a params hint still fills a genuine gap (no trace conflict)", () => {
  let out = Iroh.translate("function h(a) { return a + 1; }", {
    to: "cpp",
    types: { functions: { h: { params: ["int"], returns: "int" } } },
  });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /int h\(int a\)/);
});

checkBothWays(
  "division by zero yields the JS infinities and NaN",
  "console.log(1 / 0); console.log(-1 / 0); console.log(0 / 0); console.log(6 / 2);",
  "Infinity\n-Infinity\nNaN\n3\n"
);

test("jsdiv: a zero divisor inside a function yields the JS result", { skip: !HAS_PYTHON }, () => {
  let js = "function f(a, b) { return a / b; } console.log(f(1, 0)); console.log(f(-1, 0)); console.log(f(0, 0)); console.log(f(6, 2));";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "Infinity\n-Infinity\nNaN\n3\n");
});

// The helper body must stay within the back-translatable token
// set (the A10 discipline), zero-divisor manufacture included.
test("jsdiv: the helper back-translates (round-trip) with a zero divisor", { skip: !HAS_PYTHON }, () => {
  let fnSrc = "function f(a, b) { return a / b; }";
  let py = Iroh.translate(fnSrc, { to: "python" });
  assert.equal(py.report.ok, true, JSON.stringify(py.report.unsupported));
  let defBlock = py.code.split("\n\n").find((b) => b.indexOf("def __iroh_jsdiv") === 0);
  assert.ok(defBlock, "expected the __iroh_jsdiv def in:\n" + py.code);
  assert.ok(defBlock.indexOf("isinstance") === -1, "helper body must not use isinstance:\n" + defBlock);
  assert.ok(defBlock.indexOf("float(") === -1, "helper body must not call float():\n" + defBlock);
  let back = Iroh.translate(py.code, { from: "python", to: "javascript" });
  assert.equal(back.report.ok, true, JSON.stringify(back.report.unsupported));
  for (let [a, b, want] of [[6, 2, 3], [1, 0, Infinity], [-1, 0, -Infinity]]) {
    let rt = Iroh.trace(back.code + " f(" + a + ", " + b + ");").result;
    assert.equal(rt, want, "round-trip differs on f(" + a + ", " + b + ")");
  }
  let nan = Iroh.trace(back.code + " f(0, 0);").result;
  assert.ok(Number.isNaN(nan), "round-tripped f(0, 0) must be NaN, got " + nan);
});

checkBothWays(
  "modulo by zero is NaN, not a crash",
  "console.log(10 % 0); console.log(-10 % 0);",
  "NaN\nNaN\n"
);

checkBothWays(
  "modulo by a zero-valued variable is NaN, not a crash",
  "let b = 0; console.log(10 % b); console.log(10 % 3);",
  "NaN\n1\n"
);

test("C++ '%' keeps the native operator for a provably nonzero literal divisor", () => {
  let out = Iroh.translate("console.log(10 % 3);", { to: "cpp" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /10 % 3/);
  assert.ok(out.code.indexOf("std::fmod(10, 3)") === -1, "literal divisor must stay native:\n" + out.code);
  let guarded = Iroh.translate("let b = 0; console.log(10 % b);", { to: "cpp" });
  assert.equal(guarded.report.ok, true, JSON.stringify(guarded.report.unsupported));
  assert.match(guarded.code, /std::fmod\(10, b\)/);
});

test("C++ '%=' on an int variable with a possibly-zero divisor refuses", () => {
  let variable = Iroh.translate("let x = 10; let b = 0; x %= b; console.log(x);", { to: "cpp" });
  assert.equal(variable.report.ok, false);
  assert.match(variable.report.unsupported[0].message, /cannot hold/);
  let literal = Iroh.translate("let x = 10; x %= 0; console.log(x);", { to: "cpp" });
  assert.equal(literal.report.ok, false);
  assert.match(literal.report.unsupported[0].message, /cannot hold/);
});

test("C++ '%=' on a double variable goes through std::fmod", { skip: !HAS_GPP }, () => {
  let zero = Iroh.translate("let x = 10.5; let b = 0; x %= b; console.log(x);", { to: "cpp" });
  assert.equal(zero.report.ok, true, JSON.stringify(zero.report.unsupported));
  assert.match(zero.code, /std::fmod\(x, b\)/);
  let runZero = runCpp(zero.code);
  assert.equal(runZero.compiled, true, "g++ failed: " + runZero.stderr + "\ncode:\n" + zero.code);
  assert.equal(runZero.stdout, "NaN\n");
  let fine = Iroh.translate("let x = 10.5; x %= 3; console.log(x);", { to: "cpp" });
  assert.equal(fine.report.ok, true, JSON.stringify(fine.report.unsupported));
  let runFine = runCpp(fine.code);
  assert.equal(runFine.compiled, true, "g++ failed: " + runFine.stderr + "\ncode:\n" + fine.code);
  assert.equal(runFine.stdout, "1.5\n");
});

checkBothWays(
  "'%=' with a nonzero literal divisor",
  "let x = 10; x %= 3; console.log(x);",
  "1\n"
);

test("a function-mediated % NaN prints as NaN on the Python leg", { skip: !HAS_PYTHON }, () => {
  let js = "function g(a, b) { return a % b; } console.log(g(10, 2)); console.log(g(10, 0));";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "0\nNaN\n");
});

test("a function-mediated % NaN formats by value at every Python string boundary", { skip: !HAS_PYTHON }, () => {
  for (let tail of [
    "console.log('r=' + g(10, 0));",
    "console.log(String(g(10, 0)));",
    "console.log(`r=${g(10, 0)}`);",
    "console.log(g(10, 0) + 1);",
  ]) {
    let js = "function g(a, b) { return a % b; } console.log(g(10, 2)); " + tail;
    let out = Iroh.translate(js, { to: "python" });
    assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
    let run = runPython(out.code);
    assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
    let jsRun = runNode(js);
    assert.equal(run.stdout, jsRun.stdout, "divergence for " + JSON.stringify(tail));
  }
});

// --- Patch sweep (2026-12-16): the last flagged residuals ----------
// (1) Python-leg compound assignment bypassed the jsmod/jsdiv
// helpers entirely: "x %= 0" and "x /= 0" raised ZeroDivisionError
// (JS: NaN / the infinities), "x %= 3" kept Python's floored sign
// for a negative dividend, and "x /= 5" stored a float where the
// binary path keeps an int. Statement-position "%=" and "/=" now
// route through __iroh_jsmod / __iroh_jsdiv — the same forms the
// expanded "x = x % d" emits — for identifier targets and for
// side-effect-free member targets; a target containing a call
// keeps the native form.
// (2) A Python-leg function that assigns a top-level variable
// emitted a def with no `global` declaration, so the write (and
// any earlier read) died with UnboundLocalError. emitFunction now
// computes the names a def writes that resolve to top-level
// declarations — excluding params, locals, and names bound by an
// enclosing function — and declares them `global`.
// (3) C++ "%=" on a member target kept the native form: a double
// array element never compiled, an int element with a possibly-
// zero divisor SIGFPEd. A double element now goes through
// __iroh_jsmodassign (a reference parameter, so the target is
// evaluated once); an int element with a possibly-zero divisor
// refuses, like the variable case; a provably nonzero literal
// divisor keeps the native operator.

test("Python: '%=' by zero yields NaN instead of raising", { skip: !HAS_PYTHON }, () => {
  let js = "let x = 10; x %= 0; console.log(x !== x);";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /x = __iroh_jsmod\(x, 0\)/);
  assert.ok(out.code.indexOf("x %= 0") === -1, "native form must not survive:\n" + out.code);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "true\n");
});

test("Python: '/=' by zero yields the JS infinities and NaN", { skip: !HAS_PYTHON }, () => {
  let js =
    "let x = 10; x /= 0; console.log(x > 999999);" +
    " let y = -10; y /= 0; console.log(y < -999999);" +
    " let w = 0; w /= 0; console.log(w !== w);";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /x = __iroh_jsdiv\(x, 0\)/);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "true\ntrue\ntrue\n");
});

checkBothWays(
  "compound '%=' keeps the truncated sign",
  "let x = -5; x %= 3; console.log(x);",
  "-2\n"
);

checkBothWays(
  "compound '%=' on an int array element with a nonzero literal divisor",
  "let a = [10, 20]; a[0] %= 3; console.log(a[0]);",
  "1\n"
);

checkBothWays(
  "compound '%=' on an array element keeps the truncated sign",
  "let a = [-5, 20]; a[0] %= 3; console.log(a[0]);",
  "-2\n"
);

test("Python: compound '/=' stores JS-shaped quotients", { skip: !HAS_PYTHON }, () => {
  let js = "let x = 10; x /= 5; console.log(x); x /= 4; console.log(x);";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "2\n0.5\n");
});

test("Python: '%=' by zero on an array element yields NaN instead of raising", { skip: !HAS_PYTHON }, () => {
  let js = "let a = [10, 20]; a[0] %= 0; console.log(a[0] !== a[0]);";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /a\[0\] = __iroh_jsmod\(a\[0\], 0\)/);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "true\n");
});

test("Python: a compound target containing a call keeps the native form", { skip: !HAS_PYTHON }, () => {
  let js = "function idx() { return 0; } let a = [10.5, 1.5]; a[idx()] %= 3; console.log(a[0]);";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /a\[idx\(\)\] %= 3/);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "1.5\n");
});

test("Python: a function writing a top-level variable declares it global", { skip: !HAS_PYTHON }, () => {
  let js = "let a = 3; function f() { a = a + 1; return a; } console.log(f()); console.log(f());";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /def f\(\):\n    global a\n/);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "4\n5\n");
});

test("Python: a compound write to a top-level variable declares it global", { skip: !HAS_PYTHON }, () => {
  let js = "let a = 3; function f() { a += 10; return a; } console.log(f()); console.log(a);";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /global a/);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "13\n13\n");
});

test("Python: locals and params shadow the global of the same name", { skip: !HAS_PYTHON }, () => {
  let local = Iroh.translate(
    "let a = 1; function f() { let a = 10; a = a + 1; return a; } console.log(f()); console.log(a);",
    { to: "python" }
  );
  assert.equal(local.report.ok, true, JSON.stringify(local.report.unsupported));
  assert.ok(local.code.indexOf("global a") === -1, "a local must not be declared global:\n" + local.code);
  let runLocal = runPython(local.code);
  assert.equal(runLocal.status, 0, "python failed: " + runLocal.stderr + "\ncode:\n" + local.code);
  assert.equal(runLocal.stdout, "11\n1\n");
  let param = Iroh.translate(
    "let a = 1; function f(a) { a = a + 1; return a; } console.log(f(10)); console.log(a);",
    { to: "python" }
  );
  assert.equal(param.report.ok, true, JSON.stringify(param.report.unsupported));
  assert.ok(param.code.indexOf("global a") === -1, "a param must not be declared global:\n" + param.code);
  let runParam = runPython(param.code);
  assert.equal(runParam.status, 0, "python failed: " + runParam.stderr + "\ncode:\n" + param.code);
  assert.equal(runParam.stdout, "11\n1\n");
});

test("Python: several globals written by one function share one declaration", { skip: !HAS_PYTHON }, () => {
  let js = "let a = 1; let b = 2; function f() { a = a + 1; b = b + 10; return a + b; } console.log(f());";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /global a, b/);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "14\n");
});

test("Python: a read-only function gets no global declaration", { skip: !HAS_PYTHON }, () => {
  let out = Iroh.translate("let a = 7; function f() { return a * 2; } console.log(f());", { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.ok(out.code.indexOf("global ") === -1, "no write, no declaration:\n" + out.code);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "14\n");
});

test("Python: a nested function writing a top-level variable declares it global", { skip: !HAS_PYTHON }, () => {
  let js = "let a = 1; function outer() { function inner() { a = a + 1; return a; } return inner(); } console.log(outer());";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /def inner\(\):\n        global a\n/);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "2\n");
});

checkBothWays(
  "compound '%=' on a double array element",
  "let a = [10.5, 1.5]; a[0] %= 3; console.log(a[0]);",
  "1.5\n"
);

test("C++ '%=' on a double array element goes through __iroh_jsmodassign, target evaluated once", { skip: !HAS_GPP }, () => {
  let js = "function idx() { return 0; } let a = [10.5, 1.5]; a[idx()] %= 3; console.log(a[0]);";
  let out = Iroh.translate(js, { to: "cpp" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /double __iroh_jsmodassign\(double& t, double b\)/);
  assert.match(out.code, /__iroh_jsmodassign\(a\[idx\(\)\], 3\)/);
  let assignLine = out.code.split("\n").find((l) => l.indexOf("__iroh_jsmodassign(a[") !== -1);
  assert.equal(assignLine.split("a[idx()]").length - 1, 1, "target must be evaluated once:\n" + assignLine);
  let run = runCpp(out.code);
  assert.equal(run.compiled, true, "g++ failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "1.5\n");
  let zero = Iroh.translate("let a = [10.5, 1.5]; let b = 0; a[0] %= b; console.log(a[0]);", { to: "cpp" });
  assert.equal(zero.report.ok, true, JSON.stringify(zero.report.unsupported));
  let runZero = runCpp(zero.code);
  assert.equal(runZero.compiled, true, "g++ failed: " + runZero.stderr + "\ncode:\n" + zero.code);
  assert.equal(runZero.status, 0, "program failed: " + runZero.stderr);
  // The stored value is NaN (fmod by zero). Follow-up 6 recorded
  // its spelling as std::cout's "-nan" — inferType did not type
  // member reads, so the print boundary could not route the
  // element through __iroh_jsnum. Follow-up 7's jsTypeOf types
  // the element read, so the spelling is now exactly JS's.
  assert.equal(runZero.stdout, "NaN\n");
});

test("C++ '%=' on an int array element with a possibly-zero divisor refuses", () => {
  let literal = Iroh.translate("let a = [10, 20]; a[0] %= 0; console.log(a[0]);", { to: "cpp" });
  assert.equal(literal.report.ok, false);
  assert.match(literal.report.unsupported[0].message, /element's int type cannot hold/);
  let variable = Iroh.translate("let a = [10, 20]; let b = 0; a[0] %= b; console.log(a[0]);", { to: "cpp" });
  assert.equal(variable.report.ok, false);
  assert.match(variable.report.unsupported[0].message, /element's int type cannot hold/);
});

// --- Follow-up 7 (2026-12-16): the sweep's three adjacent flags ---
// (1) C++ compound "/=" on an int target kept the native form:
// it truncated the fractional quotient (10 /= 4 stored 2, JS
// stores 2.5) and SIGFPEd on a zero divisor. The "/=" twin of
// the "%=" doctrine: an int target refuses (a provably nonzero
// divisor does not rescue it — two ints' quotient is fractional
// in general), except a divisor of literally 1 or -1, whose
// quotient an int holds exactly. A double target needs no
// branch: native /= on doubles IS the JS semantics.
// (2) A Python-leg nested function writing an ENCLOSING
// function's local still died with UnboundLocalError — the
// closure sibling of Follow-up 6's global-write fix. Such a
// write now declares `nonlocal`; the scope stack records each
// def's true locals (bound minus its own global/nonlocal
// names), so a name the enclosing def itself declares `global`
// is not mistaken for an enclosing binding.
// (3) The variable/member-mediated NaN and Infinity SPELLING
// family: a non-finite value stored into an int-evidenced
// variable or element printed "nan"/"inf" (Python) or "-nan"
// (C++ member reads). Two contained changes: jsTypeOf, this
// emitter's view of inferType, types computed element reads
// from the array's std::vector<T> (and applies inferType's own
// "%"/"/" rule to emitter-view operand types); and a Python
// may-double analysis routes names and elements that may hold
// a double through __iroh_jsnum at the string boundaries.

test("C++ '/=' on an int variable refuses (fractional quotient, zero divisor)", () => {
  let frac = Iroh.translate("let x = 10; x /= 4; console.log(x);", { to: "cpp" });
  assert.equal(frac.report.ok, false);
  assert.match(frac.report.unsupported[0].message, /variable's int type cannot hold/);
  let literalZero = Iroh.translate("let x = 10; x /= 0; console.log(x);", { to: "cpp" });
  assert.equal(literalZero.report.ok, false);
  assert.match(literalZero.report.unsupported[0].message, /variable's int type cannot hold/);
  let varZero = Iroh.translate("let x = 10; let d = 0; x /= d; console.log(x);", { to: "cpp" });
  assert.equal(varZero.report.ok, false);
  assert.match(varZero.report.unsupported[0].message, /variable's int type cannot hold/);
  let doubleDivisor = Iroh.translate("let x = 10; x /= 2.5; console.log(x);", { to: "cpp" });
  assert.equal(doubleDivisor.report.ok, false);
  assert.match(doubleDivisor.report.unsupported[0].message, /variable's int type cannot hold/);
});

test("C++ '/=' on an int array element refuses", () => {
  let frac = Iroh.translate("let a = [10, 20]; a[0] /= 4; console.log(a[0]);", { to: "cpp" });
  assert.equal(frac.report.ok, false);
  assert.match(frac.report.unsupported[0].message, /element's int type cannot hold/);
  let zero = Iroh.translate("let a = [10, 20]; a[0] /= 0; console.log(a[0]);", { to: "cpp" });
  assert.equal(zero.report.ok, false);
  assert.match(zero.report.unsupported[0].message, /element's int type cannot hold/);
});

checkBothWays(
  "compound '/=' on a double variable",
  "let x = 10.5; x /= 2; console.log(x);",
  "5.25\n"
);

checkBothWays(
  "compound '/=' by zero on a double variable yields Infinity",
  "let x = 10.5; x /= 0; console.log(x);",
  "Infinity\n"
);

checkBothWays(
  "compound '/=' with a unit divisor on an int variable stays native",
  "let x = 10; x /= 1; console.log(x); x /= -1; console.log(x);",
  "10\n-10\n"
);

checkBothWays(
  "compound '/=' with a unit divisor on an int array element stays native",
  "let a = [10, 20]; a[0] /= -1; console.log(a[0]);",
  "-10\n"
);

test("Python: a nested function writing an enclosing local declares it nonlocal", { skip: !HAS_PYTHON }, () => {
  let js = "function outer() { let n = 1; function inner() { n = n + 1; return n; } return inner(); } console.log(outer());";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /def inner\(\):\n        nonlocal n\n/);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "2\n");
});

test("Python: a nested compound write to an enclosing local declares it nonlocal", { skip: !HAS_PYTHON }, () => {
  let js = "function outer() { let n = 1; function inner() { n += 10; return n; } inner(); return n; } console.log(outer());";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /nonlocal n/);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "11\n");
});

test("Python: a nested write to an enclosing parameter declares it nonlocal", { skip: !HAS_PYTHON }, () => {
  let js = "function outer(n) { function inner() { n = n + 1; return n; } return inner(); } console.log(outer(10));";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /nonlocal n/);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "11\n");
});

test("Python: a two-level nested write finds the middle def's local through the inner def", { skip: !HAS_PYTHON }, () => {
  let js = "function a() { let n = 1; function b() { function c() { n = n + 1; return n; } return c(); } return b(); } console.log(a());";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /def c\(\):\n            nonlocal n\n/);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "2\n");
});

test("Python: a name the enclosing def declares global is global in the nested def too, never nonlocal", { skip: !HAS_PYTHON }, () => {
  // The enclosing def's own write takes `global g`, so g is NOT
  // an enclosing binding: a nested def declaring `nonlocal g`
  // would be a SyntaxError in Python (no binding for nonlocal).
  // The scope stack records true locals only, so the nested def
  // correctly takes `global` as well.
  let js = "let g = 1; function outer() { g = 5; function inner() { g = g + 1; return g; } return inner(); } console.log(outer()); console.log(g);";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.ok(out.code.indexOf("nonlocal") === -1, "no nonlocal may be emitted:\n" + out.code);
  assert.match(out.code, /def inner\(\):\n        global g\n/);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "6\n6\n");
});

test("Python: a nested def with its own local of the same name declares nothing (control)", { skip: !HAS_PYTHON }, () => {
  let js = "function outer() { let n = 1; function inner() { let n = 5; n = n + 1; return n; } return inner(); } console.log(outer());";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.ok(out.code.indexOf("nonlocal") === -1, "own local, no declaration:\n" + out.code);
  assert.ok(out.code.indexOf("global n") === -1, "own local, no declaration:\n" + out.code);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "6\n");
});

test("Python: a nested def writing a true global still declares global, never nonlocal (control)", { skip: !HAS_PYTHON }, () => {
  let js = "let g = 1; function outer() { function inner() { g = g + 1; return g; } return inner(); } console.log(outer());";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.ok(out.code.indexOf("nonlocal") === -1, "a global-only name must not be declared nonlocal:\n" + out.code);
  assert.match(out.code, /global g/);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "2\n");
});

test("Python: a non-finite value stored into an int variable prints with its JS spelling", { skip: !HAS_PYTHON }, () => {
  let js = "let x = 10; x %= 0; console.log(x); let y = 10; y /= 0; console.log(y); let z = -10; z /= 0; console.log(z);";
  let out = Iroh.translate(js, { to: "python" });
  assert.equal(out.report.ok, true, JSON.stringify(out.report.unsupported));
  assert.match(out.code, /__iroh_jsnum\(x\)/);
  let run = runPython(out.code);
  assert.equal(run.status, 0, "python failed: " + run.stderr + "\ncode:\n" + out.code);
  assert.equal(run.stdout, "NaN\nInfinity\n-Infinity\n");
});

test("Python: a non-finite value reaching an int variable by plain assignment or return prints as NaN", { skip: !HAS_PYTHON }, () => {
  let plain = Iroh.translate("let x = 10; x = x % 0; console.log(x);", { to: "python" });
  assert.equal(plain.report.ok, true, JSON.stringify(plain.report.unsupported));
  let runPlain = runPython(plain.code);
  assert.equal(runPlain.status, 0, "python failed: " + runPlain.stderr + "\ncode:\n" + plain.code);
  assert.equal(runPlain.stdout, "NaN\n");
  let viaCall = Iroh.translate("function f() { return 0 / 0; } let x = 10; x = f(); console.log(x);", { to: "python" });
  assert.equal(viaCall.report.ok, true, JSON.stringify(viaCall.report.unsupported));
  let runCall = runPython(viaCall.code);
  assert.equal(runCall.status, 0, "python failed: " + runCall.stderr + "\ncode:\n" + viaCall.code);
  assert.equal(runCall.stdout, "NaN\n");
});

test("Python: a non-finite value stored into an int array element prints as NaN", { skip: !HAS_PYTHON }, () => {
  let compound = Iroh.translate("let a = [10, 20]; a[0] %= 0; console.log(a[0]);", { to: "python" });
  assert.equal(compound.report.ok, true, JSON.stringify(compound.report.unsupported));
  let runCompound = runPython(compound.code);
  assert.equal(runCompound.status, 0, "python failed: " + runCompound.stderr + "\ncode:\n" + compound.code);
  assert.equal(runCompound.stdout, "NaN\n");
  let plain = Iroh.translate("let a = [10, 20]; a[0] = a[0] % 0; console.log(a[0]);", { to: "python" });
  assert.equal(plain.report.ok, true, JSON.stringify(plain.report.unsupported));
  let runPlain = runPython(plain.code);
  assert.equal(runPlain.status, 0, "python failed: " + runPlain.stderr + "\ncode:\n" + plain.code);
  assert.equal(runPlain.stdout, "NaN\n");
});

test("Python: a stored NaN spells correctly at the concat, String() and template boundaries", { skip: !HAS_PYTHON }, () => {
  let concat = Iroh.translate("let x = 10; x %= 0; console.log('v=' + x);", { to: "python" });
  assert.equal(concat.report.ok, true, JSON.stringify(concat.report.unsupported));
  let runConcat = runPython(concat.code);
  assert.equal(runConcat.status, 0, "python failed: " + runConcat.stderr + "\ncode:\n" + concat.code);
  assert.equal(runConcat.stdout, "v=NaN\n");
  let str = Iroh.translate("let x = 10; x %= 0; console.log(String(x));", { to: "python" });
  assert.equal(str.report.ok, true, JSON.stringify(str.report.unsupported));
  let runStr = runPython(str.code);
  assert.equal(runStr.status, 0, "python failed: " + runStr.stderr + "\ncode:\n" + str.code);
  assert.equal(runStr.stdout, "NaN\n");
  let tpl = Iroh.translate("let x = 10; x %= 0; console.log(`v=${x}`);", { to: "python" });
  assert.equal(tpl.report.ok, true, JSON.stringify(tpl.report.unsupported));
  let runTpl = runPython(tpl.code);
  assert.equal(runTpl.status, 0, "python failed: " + runTpl.stderr + "\ncode:\n" + tpl.code);
  assert.equal(runTpl.stdout, "v=NaN\n");
});

checkBothWays(
  "a NaN stored in a double array element prints as NaN",
  "let a = [10.5, 1.5]; a[0] %= 0; console.log(a[0]);",
  "NaN\n"
);

checkBothWays(
  "an Infinity stored in a double array element prints as Infinity",
  "let a = [10.5, 1.5]; a[0] = a[0] / 0; console.log(a[0]);",
  "Infinity\n"
);

checkBothWays(
  "a remainder over a double array element compiles and runs",
  "let a = [10.5, 1.5]; console.log(a[0] % 3);",
  "1.5\n"
);

checkBothWays(
  "a remainder by zero over a double array element prints as NaN",
  "let a = [10.5, 1.5]; console.log(a[0] % 0);",
  "NaN\n"
);

checkBothWays(
  "a double array element in string concatenation",
  "let a = [1.5, 2.5]; console.log('v=' + a[0]);",
  "v=1.5\n"
);

checkBothWays(
  "a bool array element prints as true",
  "let a = [true, false]; console.log(a[0]);",
  "true\n"
);

checkBothWays(
  "a NaN stored in a double array element concatenates as NaN",
  "let a = [10.5, 1.5]; a[0] %= 0; console.log('v=' + a[0]);",
  "v=NaN\n"
);

checkBothWays(
  "String() of a NaN stored in a double array element",
  "let a = [10.5, 1.5]; a[0] %= 0; console.log(String(a[0]));",
  "NaN\n"
);
