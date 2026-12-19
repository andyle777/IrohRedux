// CLI tests — spawn `cli/iroh.js` as a child process, feed it JavaScript,
// and check the JSON lines it streams. Requires the built dist
// (`npm run build`), which the CLI loads.
"use strict";

const { test } = require("node:test");
const assert = require("node:assert/strict");
const { spawnSync } = require("node:child_process");
const path = require("node:path");

const CLI = path.join(__dirname, "..", "cli", "iroh.js");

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

test("CLI streams CALL and IF events for factorial and returns 6", () => {
  let { proc, lines } = runCli(
    `function factorial(n) {
       if (n === 0) return 1;
       return n * factorial(n - 1);
     };
     factorial(3);`,
    ["--events", "CALL,IF"]
  );
  assert.equal(proc.status, 0);
  let calls = lines.filter((l) => l.type === "event" && l.event === "FUNCTION_CALL");
  assert.ok(calls.every((call) => call.language === "javascript"));
  assert.deepEqual(calls.map((c) => c.arguments), [[3], [2], [1], [0]]);
  let results = lines.filter((l) => l.type === "event" && l.event === "FUNCTION_CALL_END");
  assert.deepEqual(results.map((r) => r.return), [1, 1, 2, 6]);
  let result = lines.find((l) => l.type === "result");
  assert.equal(result.value, 6);
});

test("CLI reads a program from stdin and filters to one category", () => {
  let { proc, lines } = runCli(`let x = [1,2,3].map(v => v * 2); x;`, ["--events", "VAR"]);
  assert.equal(proc.status, 0);
  assert.ok(lines.every((l) => l.type !== "event" || l.category === "VAR"));
  let init = lines.find((l) => l.event === "VAR_INIT");
  assert.deepEqual(init.value, [2, 4, 6]);
  assert.deepEqual(lines.find((l) => l.type === "result").value, [2, 4, 6]);
});

test("CLI awaits async programs and reports AWAIT events", () => {
  let { proc, lines } = runCli(
    `async function f() { return await Promise.resolve(42); } f();`,
    ["--events", "AWAIT"]
  );
  assert.equal(proc.status, 0);
  assert.equal(lines.filter((l) => l.event === "AWAIT").length, 1);
  assert.equal(lines.find((l) => l.type === "result").value, 42);
});

test("CLI reports a parse error as an error line and exits 1", () => {
  let { proc, lines } = runCli(`let x = ;`, []);
  assert.equal(proc.status, 1);
  assert.equal(lines.length, 1);
  assert.equal(lines[0].type, "error");
  assert.equal(lines[0].name, "SyntaxError");
});

test("CLI reports a runtime error after the events leading up to it", () => {
  let { proc, lines } = runCli(`let a = 1; throw new Error("boom");`, []);
  assert.equal(proc.status, 1);
  assert.ok(lines.some((l) => l.type === "event"));
  let error = lines.find((l) => l.type === "error");
  assert.equal(error.message, "boom");
  assert.equal(lines.find((l) => l.type === "result"), undefined);
});

test("CLI reports a non-Error throw with its value", () => {
  let { proc, lines } = runCli(`throw "cli-boom";`, []);
  assert.equal(proc.status, 1);
  let error = lines.find((l) => l.type === "error");
  assert.equal(error.name, "Error");
  assert.equal(error.message, "cli-boom");
});

test("CLI rejects an unknown event category with exit code 2", () => {
  let { proc } = runCli(`1;`, ["--events", "NOPE"]);
  assert.equal(proc.status, 2);
  assert.match(proc.stderr, /Unknown event category: NOPE/);
});

test("CLI reads a program from a --file path", () => {
  let fs = require("node:fs");
  let os = require("node:os");
  let tmp = path.join(os.tmpdir(), "iroh-cli-test-" + Date.now() + ".js");
  fs.writeFileSync(tmp, "function add(a, b) { return a + b; }; add(1, 2);");
  try {
    let proc = spawnSync(process.execPath, [CLI, "--file", tmp, "--events", "CALL"], {
      encoding: "utf8",
    });
    assert.equal(proc.status, 0);
    let lines = proc.stdout.split("\n").filter(Boolean).map((l) => JSON.parse(l));
    assert.equal(lines.find((l) => l.type === "result").value, 3);
  } finally {
    fs.unlinkSync(tmp);
  }
});

test("CLI --no-result omits the result line", () => {
  let { proc, lines } = runCli(`42;`, ["--events", "VAR", "--no-result"]);
  assert.equal(proc.status, 0);
  assert.equal(lines.find((l) => l.type === "result"), undefined);
});

test("CLI rejects conflicting modes before reading the file (exit 2)", () => {
  // --direct + --translate on a missing file: the mode error (exit 2)
  // must win over the file-read error (exit 1).
  let proc = spawnSync(process.execPath, [CLI, "/definitely/missing.js", "--direct", "--translate", "python"], { encoding: "utf8" });
  assert.equal(proc.status, 2);
  assert.match(proc.stderr, /--translate/);
  let live = runCli("1;", ["--translate", "python", "--live"]);
  assert.equal(live.proc.status, 2);
  assert.match(live.proc.stderr, /--translate/);
  let events = runCli("1;", ["--direct", "--events", "CALL"]);
  assert.equal(events.proc.status, 2);
  assert.match(events.proc.stderr, /--events/);
  let include = runCli("1;", ["--include-events", "CALL"]);
  assert.equal(include.proc.status, 2);
  assert.match(include.proc.stderr, /--include-events/);
});

test("CLI --direct honours --analyze, --scan and --live together", () => {
  let { proc, lines } = runCli(
    "let i = 0; let total = 0; while (i < 10000) { total += i; i++; } total;",
    ["--direct", "--analyze", "--scan", "--live"]
  );
  assert.equal(proc.status, 0);
  assert.ok(lines.filter((l) => l.type === "event").every((line) => line.language === "javascript"));
  assert.ok(lines.find((l) => l.type === "directive"), "a directive line streamed");
  assert.ok(lines.find((l) => l.type === "live-finding"), "a live-finding line streamed");
  assert.ok(lines.find((l) => l.type === "direct-summary"), "a direct-summary line closed the run");
  assert.ok(lines.find((l) => l.type === "analysis"), "an analysis line followed");
  assert.ok(lines.find((l) => l.type === "scan"), "a scan line followed");
  let summary = lines.find((l) => l.type === "direct-summary");
  assert.equal(summary.directives.length, 1);
});

test("CLI --direct runs top-level await from stdin", () => {
  let { proc, lines } = runCli(
    "await Promise.resolve(1); let i = 0; let total = 0; while (i < 10000) { total += i; i++; } total;",
    ["--direct"]
  );
  assert.equal(proc.status, 0);
  let summary = lines.find((l) => l.type === "direct-summary");
  assert.ok(summary, "a direct-summary line closed the run");
  assert.equal(summary.directives.length, 1);
  let result = lines.find((l) => l.type === "result");
  assert.equal(result.value, 4950);
});

test("CLI --direct on a module file resolves its relative imports", () => {
  // directOptions used to carry no filename, so a directed module's
  // relative imports resolved against the tracer's temp directory
  // and failed with "Cannot find module".
  let fs = require("node:fs");
  let os = require("node:os");
  let dir = fs.mkdtempSync(path.join(os.tmpdir(), "iroh-cli-direct-imports-"));
  fs.writeFileSync(path.join(dir, "helper.mjs"), "export function answer() { return 42; }\n");
  fs.writeFileSync(
    path.join(dir, "main.mjs"),
    "import { answer } from \"./helper.mjs\";\nexport const x = answer();\n"
  );
  try {
    let proc = spawnSync(process.execPath, [CLI, path.join(dir, "main.mjs"), "--direct"], { encoding: "utf8" });
    assert.equal(proc.status, 0, proc.stdout + proc.stderr);
    let lines = proc.stdout.split("\n").filter(Boolean).map((l) => JSON.parse(l));
    let result = lines.find((l) => l.type === "result");
    assert.ok(result, "a result line closed the module run");
    assert.deepEqual(result.value, { x: 42 });
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("CLI --direct runs a .mjs module file", () => {
  let fs = require("node:fs");
  let os = require("node:os");
  let tmp = path.join(os.tmpdir(), "iroh-cli-direct-" + Date.now() + ".mjs");
  fs.writeFileSync(tmp, "let i = 0; let total = 0; while (i < 10000) { total += i; i++; } total;");
  try {
    let proc = spawnSync(process.execPath, [CLI, tmp, "--direct"], { encoding: "utf8" });
    assert.equal(proc.status, 0);
    let lines = proc.stdout.split("\n").filter(Boolean).map((l) => JSON.parse(l));
    let summary = lines.find((l) => l.type === "direct-summary");
    assert.ok(summary, "a direct-summary line closed the module run");
    assert.equal(summary.directives.length, 1);
    assert.equal(summary.directives[0].appliedVia, "loop-test");
  } finally {
    fs.unlinkSync(tmp);
  }
});

test("CLI --max-events stops a runaway with an error line and the partial events", () => {
  let { proc, lines } = runCli("let i = 0; while (true) { i++; } i;", ["--max-events", "100"]);
  assert.notEqual(proc.status, 0);
  let err = lines.find((l) => l.type === "error");
  assert.ok(err, "an error line is printed");
  assert.match(err.message, /maxEvents \(100\)/);
  // Exactly maxEvents stream: the event that trips the cap is recorded
  // in the error's events but never reaches onEvent, so it is not
  // printed. (The API test checks the recorded count instead.)
  let events = lines.filter((l) => l.type === "event");
  assert.equal(events.length, 100);
});

test("CLI --max-events with a bad value is a usage error", () => {
  let { proc } = runCli("let x = 1; x;", ["--max-events", "zero"]);
  assert.equal(proc.status, 2);
});

test("CLI --verify passes when two traces agree", () => {
  let { proc, lines } = runCli(
    "let s = 0; for (let i = 0; i < 150; i++) s += i; s;",
    ["--verify"]
  );
  assert.equal(proc.status, 0);
  let verify = lines.find((l) => l.type === "verify");
  assert.ok(verify, "a verify line is printed");
  assert.equal(verify.ok, true);
  assert.ok(verify.events > 0);
});

test("CLI --verify with a non-JavaScript language is a usage error", () => {
  let { proc } = runCli("x = 1\n", ["--lang", "python", "--verify"]);
  assert.equal(proc.status, 2);
});

test("CLI --verify with --direct is a usage error", () => {
  let { proc } = runCli("let x = 1; x;", ["--direct", "--verify"]);
  assert.equal(proc.status, 2);
});

// 1.1.1 patch: `iroh --version` prints the one-line self-report
// (Fix Spec 6.7) — engine version, the dist SHA actually in this
// build, and the runtime actually running it. In a pkg binary the
// runtime is the embedded Node 18.5.0; here it is the local node.
test("CLI --version prints version, dist SHA and runtime, exit 0", () => {
  let proc = spawnSync(process.execPath, [CLI, "--version"], { encoding: "utf8" });
  assert.equal(proc.status, 0);
  let pkg = require("../package.json");
  let crypto = require("node:crypto");
  let fs = require("node:fs");
  let distSha = crypto.createHash("sha256").update(fs.readFileSync(path.join(__dirname, "..", "dist", "iroh-node.js"))).digest("hex").slice(0, 12);
  assert.equal(proc.stdout.trim(), "iroh " + pkg.version + " (engine dist iroh-node.js " + distSha + ", runtime node " + process.version + ")");
});

// Minor fix (2026-11-22): the python / irohscript / basic legs
// already redirect the traced program's own stdout to stderr while
// it runs, so stdout stays a clean JSONL stream. The JavaScript leg
// runs in-process, so a traced console.log used to write to real
// stdout, mixing program output into the event lines and breaking
// the lines-are-JSON contract. The CLI now reroutes a traced
// program's console.log / console.info to stderr for the duration
// of the run; every stdout line must stay parseable JSON.
test("CLI keeps stdout pure JSONL and reroutes a traced program's console.log to stderr", () => {
  let proc = spawnSync(process.execPath, [CLI], {
    input: 'console.log("MARK_LOG");\nconsole.info("MARK_INFO");\n23 + 19\n',
    encoding: "utf8",
  });
  assert.equal(proc.status, 0);
  // Every stdout line must parse: the program's own prints may not
  // leak into the stream (they would fail this parse).
  let lines = proc.stdout.split("\n").filter(Boolean).map((line) => JSON.parse(line));
  assert.ok(lines.length > 1, "expected event lines plus a result line");
  let result = lines[lines.length - 1];
  assert.equal(result.type, "result");
  assert.equal(result.value, 42);
  assert.ok(proc.stderr.includes("MARK_LOG"), "console.log output goes to stderr");
  assert.ok(proc.stderr.includes("MARK_INFO"), "console.info output goes to stderr");
});

// Self-scan round 3, bug 4: --direct --synthesize used to exit 0
// with a plain direct-summary — the --direct branch returns first,
// so the --synthesize branch (and its "--synthesize cannot be
// combined with --direct" check inside it) was never reached and
// --synthesize was silently dropped. The conflict is now validated
// up front with the other flag conflicts (exit 2), and --synthesize
// alone still produces a synth-summary.
test("CLI --direct --synthesize is a usage error, --synthesize alone still works", () => {
  let fs = require("node:fs");
  let os = require("node:os");
  let dir = fs.mkdtempSync(path.join(os.tmpdir(), "iroh-cli-direct-synth-"));
  let file = path.join(dir, "prog.js");
  fs.writeFileSync(file, "function classify(x) { if (x > 10) { return \"big\"; } return \"small\"; }", "utf8");
  try {
    let both = spawnSync(process.execPath, [CLI, file, "--direct", "--synthesize", "--entry", "classify"], { encoding: "utf8" });
    assert.equal(both.status, 2, "combined flags must exit 2, not 0; stdout: " + both.stdout.slice(0, 300));
    assert.match(both.stderr, /--synthesize cannot be combined with --direct/);
    assert.ok(!both.stdout.includes("direct-summary"), "no direct run may happen on a usage error");
    assert.ok(!both.stdout.includes("synth-summary"), "no synth run may happen on a usage error");
    let synth = spawnSync(process.execPath, [CLI, file, "--synthesize", "--entry", "classify", "--seeds", "[[5]]"], { encoding: "utf8" });
    assert.equal(synth.status, 0, "synthesize alone must still exit 0; stderr: " + synth.stderr.slice(0, 300));
    let lines = synth.stdout.split("\n").filter(Boolean).map((line) => JSON.parse(line));
    assert.ok(lines.find((l) => l.type === "synth-summary"), "a synth-summary line is printed");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

// Self-scan round 3, bug 6: withProgramOutputOnStderr used to swap
// only console.log / console.info, but console.debug and
// console.dir also write to stdout in Node, and
// process.stdout.write bypasses console entirely — all three leaked
// non-JSON lines into stdout. Every stdout line must still parse,
// and all four marks must land on stderr.
test("CLI keeps stdout pure JSONL for console.debug, console.dir and direct stdout writes too", () => {
  let proc = spawnSync(process.execPath, [CLI], {
    input: 'console.log("MARK_LOG");\nconsole.debug("MARK_DEBUG");\nconsole.dir({mark:"MARK_DIR"});\nprocess.stdout.write("MARK_RAW\\n");\n23 + 19\n',
    encoding: "utf8",
  });
  assert.equal(proc.status, 0, "stderr: " + proc.stderr.slice(0, 300));
  // Every stdout line must parse: a leaked print would be a bare
  // MARK_* line and fail this parse. (Do NOT assert
  // !stdout.includes("MARK_..."): the marks legitimately appear
  // inside JSON event lines as traced literal values — the leak
  // detector is the per-line parse, not a substring search.)
  let lines = proc.stdout.split("\n").filter(Boolean).map((line) => JSON.parse(line));
  assert.ok(lines.length > 1, "expected event lines plus a result line");
  let result = lines[lines.length - 1];
  assert.equal(result.type, "result");
  assert.equal(result.value, 42);
  assert.ok(proc.stderr.includes("MARK_LOG"), "console.log output goes to stderr");
  assert.ok(proc.stderr.includes("MARK_DEBUG"), "console.debug output goes to stderr");
  assert.ok(proc.stderr.includes("MARK_DIR"), "console.dir output goes to stderr");
  assert.ok(proc.stderr.includes("MARK_RAW"), "direct stdout.write goes to stderr");
});

// Self-scan round 3.1 follow-up, closed in the Track A round:
// fs.writeSync(1, …) writes to the raw descriptor and bypassed
// BOTH redirect layers (the console swap and the
// process.stdout.write swap), so a module program could still
// leak a non-JSON line into the CLI's stdout. withProgramOutput-
// OnStderr now also rewrites fd 1 to fd 2 in fs.writeSync /
// fs.write for the run. Fails on the old code (MARK_WRITESYNC is
// a bare stdout line and the parse below throws) and passes on
// the fixed one (both marks on stderr, stdout pure JSONL).
test("CLI keeps stdout pure JSONL when a module writes to fd 1 through fs", () => {
  let fs = require("node:fs");
  let os = require("node:os");
  let tmp = path.join(os.tmpdir(), "iroh-cli-fd1-" + Date.now() + ".mjs");
  fs.writeFileSync(tmp,
    "import fs from \"node:fs\";\n" +
    "fs.writeSync(1, \"MARK_WRITESYNC\\n\");\n" +
    "await new Promise((resolve) => { fs.write(1, \"MARK_WRITE\\n\", () => resolve()); });\n" +
    "export const x = 42;\n");
  try {
    let proc = spawnSync(process.execPath, [CLI, tmp], { encoding: "utf8" });
    assert.equal(proc.status, 0, "stderr: " + proc.stderr.slice(0, 300));
    let lines = proc.stdout.split("\n").filter(Boolean).map((line) => JSON.parse(line));
    assert.ok(lines.length > 1, "expected event lines on stdout");
    assert.ok(proc.stderr.includes("MARK_WRITESYNC"), "fs.writeSync(1) output goes to stderr");
    assert.ok(proc.stderr.includes("MARK_WRITE"), "fs.write(1) output goes to stderr");
  } finally {
    fs.unlinkSync(tmp);
  }
});

// Self-scan round 3.1, item 1: --translate runs an evidence trace
// in-process and used to silence only console.log, so a program's
// console.dirxml (which writes straight to the stdout stream, not
// through console.log) and a direct process.stdout.write leaked
// non-JSON lines into stdout ahead of the translation line. Both
// are silenced for the evidence trace now, so stdout is exactly
// the one translation line. (console.table / timeEnd / count route
// through the swapped console.log and were already silenced —
// they are in the program to pin that down too.)
test("CLI --translate keeps stdout pure JSONL for console.dirxml and direct stdout writes", () => {
  let proc = spawnSync(process.execPath, [CLI, "--translate", "python"], {
    input: 'console.dirxml({mark:"MARK_DIRXML"});\nprocess.stdout.write("MARK_RAW\\n");\nconsole.table([{mark:"MARK_TABLE"}]);\nfunction f(x) { return x + 1; }\n',
    encoding: "utf8",
  });
  // The translation itself is incomplete (dirxml / stdout.write /
  // table are not in the v1 scope), so exit 1 — but stdout must
  // still be pure JSONL: exactly the one translation line.
  assert.equal(proc.status, 1, "stderr: " + proc.stderr.slice(0, 300));
  let lines = proc.stdout.split("\n").filter(Boolean).map((line) => JSON.parse(line));
  assert.equal(lines.length, 1, "stdout must be exactly the translation line, got: " + proc.stdout.slice(0, 300));
  assert.equal(lines[0].type, "translation");
  assert.ok(!proc.stdout.includes("MARK_"), "no program mark may leak into stdout");
  assert.ok(!proc.stderr.includes("MARK_DIRXML"), "evidence output is silenced, not redirected to stderr");
  assert.ok(!proc.stderr.includes("MARK_RAW"), "evidence output is silenced, not redirected to stderr");
});

// Self-scan round 3.1, item 1: the traced-run redirect now covers
// every stdout-writing console method explicitly, through one
// Console instance bound to stderr (table formatting, timers,
// counters and group indentation all carry per-instance state).
// Measured on Node 24 these already landed on stderr indirectly —
// table / timeEnd / timeLog / count / group through the swapped
// console.log, dirxml / clear through the swapped
// process.stdout.write — so this test passes on the old code too;
// it locks the contract in so a Node change to those internals
// cannot silently reopen the leak. The test that fails on old code
// is the --translate one above: that path swapped only console.log.
test("CLI keeps stdout pure JSONL for every stdout-writing console method", () => {
  let proc = spawnSync(process.execPath, [CLI], {
    input: 'console.table([{mark:"MARK_TABLE"}]);\nconsole.time("MARK_TIMER");\nconsole.timeEnd("MARK_TIMER");\nconsole.time("MARK_TIMER2");\nconsole.timeLog("MARK_TIMER2");\nconsole.count("MARK_COUNT");\nconsole.countReset("MARK_COUNT");\nconsole.count("MARK_COUNT");\nconsole.group("MARK_GROUP");\nconsole.log("MARK_IN_GROUP");\nconsole.groupCollapsed("MARK_GC");\nconsole.log("MARK_GC_IN");\nconsole.groupEnd();\nconsole.groupEnd();\nconsole.dirxml({mark:"MARK_DIRXML"});\nconsole.clear();\n23 + 19\n',
    encoding: "utf8",
  });
  assert.equal(proc.status, 0, "stderr: " + proc.stderr.slice(0, 300));
  let lines = proc.stdout.split("\n").filter(Boolean).map((line) => JSON.parse(line));
  assert.ok(lines.length > 1, "expected event lines plus a result line");
  let result = lines[lines.length - 1];
  assert.equal(result.type, "result");
  assert.equal(result.value, 42);
  assert.ok(proc.stderr.includes("MARK_TABLE"), "console.table output goes to stderr");
  assert.ok(proc.stderr.includes("MARK_TIMER"), "console.timeEnd/timeLog output goes to stderr");
  assert.ok(proc.stderr.includes("MARK_COUNT"), "console.count output goes to stderr");
  assert.ok(proc.stderr.includes("MARK_GROUP"), "console.group output goes to stderr");
  assert.ok(proc.stderr.includes("MARK_DIRXML"), "console.dirxml output goes to stderr");
});
