// Tests for the 0.8.0 AI analysis layer: Iroh.analyze(),
// analyzeTrace()/analyzeTraceAsync()/analyzeModule(), the toolkit
// scorecard, the perceptron in src/neurons.js, and the CLI --analyze
// flag. Every finding code has a trace that triggers it and one that
// does not.
"use strict";

const { test } = require("node:test");
const assert = require("node:assert/strict");
const { spawnSync } = require("node:child_process");
const path = require("node:path");
const Iroh = require("../dist/iroh-node.js");

const CLI = path.join(__dirname, "..", "cli", "iroh.js");

function codes(analysis) {
  return analysis.findings.map((f) => f.code);
}
function finding(analysis, code) {
  return analysis.findings.find((f) => f.code === code);
}
function analyzeCode(code, analyzeOptions) {
  return Iroh.analyzeTrace(code, { analyze: analyzeOptions || {} }).analysis;
}

test("HOT_LOOP fires at/above the threshold and not below it", () => {
  let hot = analyzeCode("let s = 0; for (let i = 0; i < 150; i++) { s += i; } s;");
  let f = finding(hot, "HOT_LOOP");
  assert.ok(f, "expected a HOT_LOOP finding");
  assert.equal(f.severity, "warning");
  assert.equal(f.evidence.iterations, 150);
  assert.equal(f.evidence.threshold, 100);
  assert.equal(f.evidence.tests, 151); // 150 true tests + 1 final false
  assert.equal(typeof f.evidence.hash, "number");
  assert.ok(f.neuron, "hotness findings carry a neuron classification");
  assert.equal(f.neuron.label, "hot");

  let cold = analyzeCode("let s = 0; for (let i = 0; i < 5; i++) { s += i; } s;");
  assert.ok(!finding(cold, "HOT_LOOP"));

  // A while loop counts the same way, and the threshold is honored.
  let wh = analyzeCode("let i = 0; let s = 0; while (i < 120) { s += i; i++; } s;");
  assert.equal(finding(wh, "HOT_LOOP").evidence.iterations, 120);
  let raised = analyzeCode("let s = 0; for (let i = 0; i < 150; i++) { s += i; } s;", { hotLoopThreshold: 200 });
  assert.ok(!finding(raised, "HOT_LOOP"));
});

test("ZERO_ITERATION_LOOP fires only for a loop whose body never ran", () => {
  let zero = analyzeCode("for (let i = 0; i < 0; i++) { console.log(i); }");
  let f = finding(zero, "ZERO_ITERATION_LOOP");
  assert.ok(f, "expected a ZERO_ITERATION_LOOP finding");
  assert.equal(f.severity, "info");
  assert.equal(f.evidence.iterations, 0);
  assert.equal(f.neuron, null);
  assert.match(f.neuronNote, /hot vs normal only/);

  let normal = analyzeCode("for (let i = 0; i < 3; i++) { console.log(i); }");
  assert.ok(!finding(normal, "ZERO_ITERATION_LOOP"));
});

test("DEEP_RECURSION fires at/above the depth threshold and not below it", () => {
  let deep = analyzeCode(
    "function factorial(n) { if (n === 0) return 1; return n * factorial(n - 1); } factorial(25);"
  );
  let f = finding(deep, "DEEP_RECURSION");
  assert.ok(f, "expected a DEEP_RECURSION finding");
  assert.equal(f.severity, "warning");
  assert.equal(f.evidence.name, "factorial");
  assert.ok(f.evidence.maxDepth >= 20);
  assert.equal(f.evidence.threshold, 20);
  assert.ok(f.neuron, "hotness findings carry a neuron classification");

  let shallow = analyzeCode(
    "function factorial(n) { if (n === 0) return 1; return n * factorial(n - 1); } factorial(5);"
  );
  assert.ok(!finding(shallow, "DEEP_RECURSION"));

  let raised = analyzeCode(
    "function factorial(n) { if (n === 0) return 1; return n * factorial(n - 1); } factorial(25);",
    { deepRecursionThreshold: 30 }
  );
  assert.ok(!finding(raised, "DEEP_RECURSION"));
});

test("REPEATED_SEQUENCE fires for a repeating call sequence and not for a single call", () => {
  let rep = analyzeCode(
    "function a() { return 1; } function b() { return a(); } for (let i = 0; i < 5; i++) { b(); }"
  );
  let f = finding(rep, "REPEATED_SEQUENCE");
  assert.ok(f, "expected a REPEATED_SEQUENCE finding");
  assert.equal(f.severity, "info");
  assert.deepEqual(f.evidence.sequence, ["b", "a"]);
  assert.equal(f.evidence.occurrences, 5);
  assert.equal(f.evidence.threshold, 3);
  assert.ok(f.neuron);

  let once = analyzeCode("function a() { return 1; } a();");
  assert.ok(!finding(once, "REPEATED_SEQUENCE"));
});

test("ONE_SIDED_BRANCH fires when one arm never runs, not when both do", () => {
  let one = analyzeCode(
    "let s = 0; for (let i = 0; i < 6; i++) { if (i >= 0) { s += 1; } else { s -= 1; } } s;"
  );
  let f = finding(one, "ONE_SIDED_BRANCH");
  assert.ok(f, "expected a ONE_SIDED_BRANCH finding");
  assert.equal(f.severity, "info");
  assert.equal(f.evidence.trueCount, 6);
  assert.equal(f.evidence.falseCount, 0);
  assert.equal(f.evidence.tests, 6);
  assert.equal(f.neuron, null);

  // A single evaluation is below the default minimum (5 tests).
  let single = analyzeCode("let x = 1; if (x > 0) { x = 2; } else { x = 3; } x;");
  assert.ok(!finding(single, "ONE_SIDED_BRANCH"));

  let both = analyzeCode(
    "let s = 0; for (let i = 0; i < 4; i++) { if (i % 2 === 0) { s += 1; } else { s -= 1; } } s;"
  );
  assert.ok(!finding(both, "ONE_SIDED_BRANCH"));
});

test("THROWING_PATH fires for caught exceptions and not for clean runs", () => {
  let caught = analyzeCode('try { throw new Error("x"); } catch (e) { console.log("caught"); }');
  let f = finding(caught, "THROWING_PATH");
  assert.ok(f, "expected a THROWING_PATH finding");
  assert.equal(f.severity, "warning");
  assert.equal(f.evidence.catches, 1);
  assert.equal(f.evidence.hashes.length, 1);
  assert.equal(f.neuron, null);

  let clean = analyzeCode("let x = 1; x;");
  assert.ok(!finding(clean, "THROWING_PATH"));
});

test("every finding cites its evidence", () => {
  let analysis = analyzeCode(
    "function f(n) { if (n === 0) return 0; return f(n - 1); } " +
    "let s = 0; for (let i = 0; i < 150; i++) { s += i; } " +
    "try { f(25); throw new Error('x'); } catch (e) { console.log('caught'); } s;"
  );
  assert.ok(analysis.findings.length >= 4, "expected several findings, got " + codes(analysis).join(","));
  for (let f of analysis.findings) {
    assert.equal(typeof f.code, "string");
    assert.ok(f.severity === "warning" || f.severity === "info");
    assert.equal(typeof f.message, "string");
    assert.ok(f.message.length > 0);
    assert.equal(typeof f.evidence, "object");
    assert.ok(f.evidence !== null);
  }
  // The summary counts match the findings.
  assert.equal(analysis.summary.findings, analysis.findings.length);
  assert.equal(
    analysis.summary.warnings + analysis.summary.infos,
    analysis.findings.length
  );
  assert.equal(analysis.summary.events, analysis.scores.overhead.events);
});

test("coverage states fired/reachable/total and the value matches the ratio", () => {
  let analysis = analyzeCode("let x = 1; x;");
  let c = analysis.scores.coverage;
  // The denominator is the reachable set (30 for JavaScript), and
  // missingCategories are the reachable ones that did not fire.
  assert.equal(c.fired + c.missingCategories.length, c.reachable);
  assert.equal(c.fired, c.firedCategories.length);
  assert.equal(c.reachable, 30);
  assert.equal(c.total, 30);
  assert.equal(c.value, Math.round((c.fired / c.reachable) * 10000) / 10000);
  assert.ok(c.firedCategories.includes("VAR"));
  assert.match(c.note, /unfiltered trace/);
  assert.match(c.note, /of 30 reachable for a javascript trace/);
});

test("fidelity counts blind spots from the source and never hides them", () => {
  let source =
    "class A { #x = 1; bump() { this.#x = 2; } }\n" +
    "let a = new A(); a.bump();\n" +
    "let p, q; [p, q] = [1, 2];";
  let withSource = Iroh.analyzeTrace(source, { analyze: { source: source } }).analysis;
  assert.equal(withSource.scores.fidelity.blindSpotStatements, 2);
  assert.equal(withSource.scores.fidelity.totalRegions,
    withSource.scores.fidelity.observedRegions +
    withSource.scores.fidelity.missingRegions + 2);
  assert.equal(withSource.scores.fidelity.value,
    Math.round((withSource.scores.fidelity.observedRegions / withSource.scores.fidelity.totalRegions) * 10000) / 10000);

  // Without a source the blind spots are uncounted (null), not zero —
  // and the known list is still stated. (analyzeTrace() defaults
  // `source` to the code, so the no-source case goes through
  // analyze() directly.)
  let noSource = Iroh.analyze(Iroh.trace("let x = 1; x;").events);
  assert.equal(noSource.scores.fidelity.blindSpotStatements, null);
  assert.deepEqual(
    noSource.scores.fidelity.knownBlindSpots.map((b) => b.kind),
    ["private-field-assignment", "destructuring-assignment"]
  );

  // A zero-iteration loop body and a one-sided arm count as missing regions.
  let missing = analyzeCode(
    "for (let i = 0; i < 0; i++) { console.log(i); } " +
    "if (1 > 0) { console.log('a'); } else { console.log('b'); } " +
    "if (1 > 0) { console.log('c'); } else { console.log('d'); }"
  );
  assert.ok(missing.scores.fidelity.missingRegions >= 1);
});

test("overhead states its denominator: statements with source, regions without", () => {
  let source = "let s = 0; for (let i = 0; i < 5; i++) { s += i; } s;";
  let withSource = Iroh.analyzeTrace(source, { analyze: { source: source } }).analysis;
  let o = withSource.scores.overhead;
  assert.equal(o.denominator, "statements");
  assert.equal(typeof o.statements, "number");
  assert.ok(o.statements > 0);
  assert.equal(o.eventsPerStatement, Math.round((o.events / o.statements) * 100) / 100);
  assert.equal(o.value, o.eventsPerStatement);

  let noSource = Iroh.analyze(Iroh.trace("let x = 1; x;").events);
  assert.equal(noSource.scores.overhead.denominator, "regions");
  assert.equal(noSource.scores.overhead.statements, null);
  assert.equal(noSource.scores.overhead.eventsPerStatement, null);
  assert.equal(noSource.scores.overhead.value, noSource.scores.overhead.eventsPerRegion);
});

test("analyze() handles an empty trace without crashing", () => {
  let analysis = Iroh.analyze([]);
  assert.deepEqual(analysis.findings, []);
  assert.equal(analysis.scores.coverage.fired, 0);
  assert.equal(analysis.scores.fidelity.value, 1);
  assert.equal(analysis.neuron.label, "normal");
  assert.deepEqual(analysis.neuron.features, { calls: 0, depth: 0, repeat: 0, imbalance: 0, mix: 0 });
});

// --- The neuron -------------------------------------------------------

test("classifyWindow is deterministic: same input, same output, twice", () => {
  let { events } = Iroh.trace("let s = 0; for (let i = 0; i < 150; i++) { s += i; } s;");
  let first = Iroh.classifyWindow(events);
  let second = Iroh.classifyWindow(events);
  assert.deepEqual(first, second);
  assert.equal(first.label, "hot");
  // The features are visible, not a black box.
  assert.deepEqual(Object.keys(first.features).sort(), ["calls", "depth", "imbalance", "mix", "repeat"]);
  for (let k of Object.keys(first.features)) {
    assert.ok(first.features[k] >= 0 && first.features[k] <= 1, k + " out of [0,1]");
  }
  let normal = Iroh.classifyWindow(Iroh.trace("let x = 1; x;").events);
  assert.equal(normal.label, "normal");
});

test("extractFeatures measures call volume on a known trace", () => {
  let { events } = Iroh.trace("function f() { return 1; } f(); f();");
  let features = Iroh.extractFeatures(events);
  assert.equal(features.calls, 2 / 50);
  assert.equal(features.imbalance, 0);
  // A top-level call enters at indent 2 (the instrumenter's frame
  // indent), so depth is 2/20 — small, but not zero.
  assert.equal(features.depth, 0.1);
});

test("a fresh perceptron learns the synthetic hot/normal task", () => {
  // Label 1 (hot) when the call feature is high, else 0 — a
  // linearly separable task, so the perceptron must converge.
  let samples = [];
  for (let ii = 0; ii < 20; ++ii) {
    let calls = ii / 19; // 0, 0.055, ..., 1
    samples.push({ x: [calls, 0.1, 0.2, 0, 0.3], y: calls > 0.5 ? 1 : 0 });
  }
  let p = Iroh.createPerceptron([0, 0, 0, 0, 0], 0);
  let updates = p.train(samples, 100, 0.1);
  assert.ok(updates > 0, "expected the perceptron to update while learning");
  let correct = 0;
  for (let s of samples) {
    if ((p.predict(s.x).label === "hot" ? 1 : 0) === s.y) correct += 1;
  }
  assert.equal(correct, samples.length);
  // Converged: a second pass over the same data changes nothing.
  assert.equal(p.train(samples, 100, 0.1), 0);
  // And training is deterministic: same start, same data, same weights.
  let q = Iroh.createPerceptron([0, 0, 0, 0, 0], 0);
  q.train(samples, 100, 0.1);
  assert.deepEqual(q.weights, p.weights);
  assert.equal(q.bias, p.bias);
});

// --- Convenience wrappers ---------------------------------------------

test("analyzeTrace traces then analyzes in one call", () => {
  let out = Iroh.analyzeTrace("let s = 0; for (let i = 0; i < 150; i++) { s += i; } s;");
  assert.equal(out.result, 11175);
  assert.ok(Array.isArray(out.events));
  assert.ok(out.events.length > 0);
  assert.equal(out.analysis.summary.events, out.events.length);
  assert.ok(finding(out.analysis, "HOT_LOOP"));
});

test("analyzeTraceAsync handles top-level await", async () => {
  let out = await Iroh.analyzeTraceAsync("let x = await Promise.resolve(42); x;");
  assert.equal(out.result, 42);
  assert.ok(out.analysis.scores.coverage.total > 0);
});

// Self-scan round 3.1 follow-up, closed in the Track A round: the
// library-level analyzeTraceAsync ran the traced program in-process
// with no stdout redirect, so a caller's stdout took the program's
// prints raw (the CLI paths got this protection in round 3). The
// run now goes through withProgramOutputOnStderrAsync: program
// output lands on stderr for the duration — including across
// awaits — and the caller's streams are restored afterwards.
// Fails on the old code (both marks captured on stdout) and passes
// on the fixed one (nothing on stdout, both marks on stderr).
test("analyzeTraceAsync keeps the traced program's prints off the caller's stdout", async () => {
  let origOut = process.stdout.write;
  let origErr = process.stderr.write;
  let outSeen = [];
  let errSeen = [];
  process.stdout.write = function (chunk, enc, cb) {
    outSeen.push(String(chunk));
    if (typeof enc === "function") enc();
    if (typeof cb === "function") cb();
    return true;
  };
  process.stderr.write = function (chunk, enc, cb) {
    errSeen.push(String(chunk));
    if (typeof enc === "function") enc();
    if (typeof cb === "function") cb();
    return true;
  };
  let out;
  try {
    out = await Iroh.analyzeTraceAsync(
      `console.log("MARK_LOG");\n` +
      `await Promise.resolve(1);\n` +
      `process.stdout.write("MARK_RAW\\n");\n` +
      `42;`
    );
  } finally {
    process.stdout.write = origOut;
    process.stderr.write = origErr;
  }
  assert.equal(out.result, 42);
  assert.ok(!outSeen.join("").includes("MARK_"), "nothing the program printed may reach the caller's stdout, got: " + outSeen.join("").slice(0, 200));
  assert.ok(errSeen.join("").includes("MARK_LOG"), "console.log output goes to stderr");
  assert.ok(errSeen.join("").includes("MARK_RAW"), "direct stdout.write goes to stderr");
});

// Item-6 extension (Track A follow-on): the sync analyzeTrace was
// measured leaking the same two lines as its async sibling — it now
// goes through withProgramOutputOnStderr (and trace() itself is
// guarded too). Fails on the old code (both marks captured on
// stdout) and passes on the fixed one (nothing on stdout, both
// marks on stderr).
test("analyzeTrace keeps the traced program's prints off the caller's stdout", () => {
  let origOut = process.stdout.write;
  let origErr = process.stderr.write;
  let outSeen = [];
  let errSeen = [];
  process.stdout.write = function (chunk, enc, cb) {
    outSeen.push(String(chunk));
    if (typeof enc === "function") enc();
    if (typeof cb === "function") cb();
    return true;
  };
  process.stderr.write = function (chunk, enc, cb) {
    errSeen.push(String(chunk));
    if (typeof enc === "function") enc();
    if (typeof cb === "function") cb();
    return true;
  };
  let out;
  try {
    out = Iroh.analyzeTrace(
      `console.log("MARK_LOG");\n` +
      `process.stdout.write("MARK_RAW\\n");\n` +
      `42;`
    );
  } finally {
    process.stdout.write = origOut;
    process.stderr.write = origErr;
  }
  assert.equal(out.result, 42);
  assert.ok(!outSeen.join("").includes("MARK_"), "nothing the program printed may reach the caller's stdout, got: " + outSeen.join("").slice(0, 200));
  assert.ok(errSeen.join("").includes("MARK_LOG"), "console.log output goes to stderr");
  assert.ok(errSeen.join("").includes("MARK_RAW"), "direct stdout.write goes to stderr");
});

test("analyzeModule analyzes a module", async () => {
  let out = await Iroh.analyzeModule("export const x = 1; export function f() { return 2; }");
  assert.equal(out.result.x, 1);
  assert.ok(Array.isArray(out.events));
  assert.equal(out.analysis.summary.events, out.events.length);
});

// --- CLI --analyze ------------------------------------------------------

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

test("CLI --analyze appends an analysis line after the result line", () => {
  let { proc, lines } = runCli(
    "let s = 0; for (let i = 0; i < 150; i++) { s += i; } s;",
    ["--analyze"]
  );
  assert.equal(proc.status, 0);
  let resultIdx = lines.findIndex((l) => l.type === "result");
  let analysisIdx = lines.findIndex((l) => l.type === "analysis");
  assert.ok(resultIdx >= 0, "expected a result line");
  assert.ok(analysisIdx > resultIdx, "analysis line must come after the result line");
  let analysis = lines[analysisIdx];
  assert.ok(codes(analysis).includes("HOT_LOOP"));
  assert.ok(analysis.scores.coverage.total > 0);
  assert.equal(analysis.neuron.label, "hot");
});

test("analyze() notes a generator closed early as an unclosed frame, treated as closed", () => {
  let { events } = Iroh.trace("function* gen() { yield 1; yield 2; } let g = gen(); g.next(); g.return();");
  let enter = events.filter((e) => e.event === "FUNCTION_ENTER").length;
  let leave = events.filter((e) => e.event === "FUNCTION_LEAVE").length;
  assert.equal(enter, 1);
  assert.equal(leave, 0);
  let analysis = Iroh.analyze(events);
  assert.ok(analysis.summary.unclosedFrames, "the unclosed frame is noted, not dropped silently");
  assert.equal(analysis.summary.unclosedFrames.count, 1);
  assert.deepEqual(analysis.summary.unclosedFrames.frames, ["gen"]);
  assert.match(analysis.summary.unclosedFrames.note, /treated as closed/);
});

test("analyze() reports no unclosed frames for a completed generator or a plain function", () => {
  let done = Iroh.trace("function* gen() { yield 1; yield 2; } let g = gen(); g.next(); g.next(); g.next();");
  assert.equal(Iroh.analyze(done.events).summary.unclosedFrames, null);
  let plain = Iroh.trace("function f(x) { return x * 2; } f(21);");
  assert.equal(Iroh.analyze(plain.events).summary.unclosedFrames, null);
});

// F4 (1.1.1): coverage denominators are per-tracer reachable sets.
// A C++ trace firing CALL and FUNCTION is 2 of 2 reachable, not 2
// of 30 — the other 28 categories are unreachable for that tracer
// by design, not missed. The reachable sets are read from each
// tracer's own emit sites; the tests below pin them by analysing
// hand-built event lists (no subprocess needed).
test("coverage denominators are per-tracer reachable sets", () => {
  let ev = (category) => ({ type: "event", event: "FUNCTION_CALL", category: category, trigger: "before", hash: 1, indent: 0 });
  // C++: CALL + FUNCTION only.
  let cpp = Iroh.analyze([ev("CALL"), ev("FUNCTION")], { language: "cpp" });
  assert.equal(cpp.scores.coverage.fired, 2);
  assert.equal(cpp.scores.coverage.reachable, 2);
  assert.equal(cpp.scores.coverage.total, 30);
  assert.equal(cpp.scores.coverage.value, 1);
  assert.deepEqual(cpp.scores.coverage.missingCategories, []);
  assert.match(cpp.scores.coverage.note, /2 of 2 reachable for a cpp trace \(30 exist in the model\)/);
  // Python: six reachable; a trace firing only CALL and FUNCTION is
  // 2 of 6, and the missing ones are named.
  let py = Iroh.analyze([ev("CALL"), ev("FUNCTION")], { language: "python" });
  assert.equal(py.scores.coverage.fired, 2);
  assert.equal(py.scores.coverage.reachable, 6);
  assert.equal(py.scores.coverage.total, 30);
  assert.equal(py.scores.coverage.value, Math.round((2 / 6) * 10000) / 10000);
  assert.deepEqual(py.scores.coverage.missingCategories, ["ASSIGN", "CATCH", "IF", "LOOP"]);
  // IrohScript: five reachable (Amendment A1 decided LOOP, so a
  // conditional loop can now fire LOOP_TEST/LOOP_ENTER).
  let iroh = Iroh.analyze([ev("CALL")], { language: "irohscript" });
  assert.equal(iroh.scores.coverage.reachable, 5);
  assert.equal(iroh.scores.coverage.value, 0.2);
  // BASIC: five reachable.
  let basic = Iroh.analyze([ev("CALL"), ev("LOOP")], { language: "basic" });
  assert.equal(basic.scores.coverage.reachable, 5);
  assert.equal(basic.scores.coverage.value, 0.4);
  // JavaScript (and an unknown language) defaults to all 30.
  let js = Iroh.analyze([ev("CALL")], { language: "javascript" });
  assert.equal(js.scores.coverage.reachable, 30);
  let unknown = Iroh.analyze([ev("CALL")], { language: "klingon" });
  assert.equal(unknown.scores.coverage.reachable, 30);
});

test("coverage never defaults a missing reachable to total", () => {
  // A coverage object from an older build has no `reachable` field.
  // A consumer must not compute coverage as fired/total by assuming
  // reachable === total — that would read a non-JS trace as JS. The
  // rule is enforced here by construction: analyze() always sets
  // `reachable`, and the note always names the denominator, so a
  // reader never has to guess. This test pins the shape.
  let ev = (category) => ({ type: "event", event: "FUNCTION_CALL", category: category, trigger: "before", hash: 1, indent: 0 });
  let cpp = Iroh.analyze([ev("CALL"), ev("FUNCTION")], { language: "cpp" });
  let c = cpp.scores.coverage;
  assert.equal(typeof c.reachable, "number");
  assert.notEqual(c.reachable, c.total);
  assert.equal(c.value, c.fired / c.reachable);
  assert.notEqual(c.value, c.fired / c.total);
});

// NVIDIA-upgrade programme (27 Dec 2026): analyze-family regressions.
test("analyzeTrace does not mutate the caller's options.analyze", () => {
  const analyze = {};
  Iroh.analyzeTrace("let x = 1; x;", { analyze });
  assert.deepEqual(analyze, {});
});
test("coverage never exceeds 1 for foreign-category events", () => {
  const events = [];
  const cats = ["THIS","UNARY","UPDATE","BINARY","LOGICAL","TERNARY","ASSIGN","ALLOC","MEMBER","LITERAL"];
  for (let i = 0; i < cats.length; i++) events.push({ category: "NOPE" + i, hash: i + 1 });
  const v = Iroh.toVector(events, { language: "cpp" });
  assert.ok(v.features.coverage <= 1, "coverage " + v.features.coverage);
  const a = Iroh.analyze(events, { language: "cpp" });
  assert.ok(a.scores.coverage.value <= 1, "coverage " + a.scores.coverage.value);
});
test("module source fidelity counts blind spots, not a silent 1", () => {
  const code = "export const x = 1;\nlet pair = [1, 2];\n[a, b] = pair;\n";
  const a = Iroh.analyze([], { source: code });
  assert.equal(a.scores.fidelity.blindSpotStatements, 1);
});
