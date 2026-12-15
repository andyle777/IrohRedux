// Tests for the modern one-shot SDK: Iroh.trace() / Iroh.traceAsync().
"use strict";

const { test } = require("node:test");
const assert = require("node:assert/strict");
const { skipIfMissing } = require("./capabilities");
const Iroh = require("../dist/iroh-node.js");

test("trace() returns events and the live result", () => {
  let { events, result } = Iroh.trace(
    `function factorial(n) {
       if (n === 0) return 1;
       return n * factorial(n - 1);
     };
     factorial(3);`,
    { events: ["CALL", "IF"] }
  );
  assert.equal(result, 6);
  let calls = events.filter((e) => e.event === "FUNCTION_CALL");
  assert.deepEqual(calls.map((c) => c.arguments), [[3], [2], [1], [0]]);
  let ends = events.filter((e) => e.event === "FUNCTION_CALL_END");
  assert.deepEqual(ends.map((e) => e.return), [1, 1, 2, 6]);
  assert.ok(events.every((e) => e.type === "event" && typeof e.hash === "number"));
});

test("trace() defaults to all categories", () => {
  let { events, result } = Iroh.trace("let x = 1; x;");
  assert.equal(result, 1);
  let categories = new Set(events.map((e) => e.category));
  assert.ok(categories.has("VAR"));
});

test("trace() accepts a comma string for events", () => {
  let { events } = Iroh.trace("let x = 1; x;", { events: "VAR" });
  assert.ok(events.length > 0);
  assert.ok(events.every((e) => e.category === "VAR"));
});

test("trace() calls onEvent for every event", () => {
  let seen = [];
  let { result } = Iroh.trace("let x = [1,2,3].map(v => v * 2); x;", {
    events: ["VAR"],
    onEvent: (e) => seen.push(e),
  });
  assert.deepEqual(result, [2, 4, 6]);
  assert.ok(seen.some((e) => e.event === "VAR_INIT" && e.name === "x"));
});

test("trace() rejects an unknown category", () => {
  assert.throws(() => Iroh.trace("1;", { events: ["NOPE"] }), /Unknown event category: NOPE/);
});

test("trace() throws a parse error before running", () => {
  assert.throws(() => Iroh.trace("let x = ;"), { name: "SyntaxError" });
});

test("trace() attaches the events that fired before a runtime error", () => {
  let caught = null;
  try {
    Iroh.trace("let a = 1; throw new Error('boom');");
  } catch (e) {
    caught = e;
  }
  assert.ok(caught);
  assert.equal(caught.message, "boom");
  assert.ok(Array.isArray(caught.events) && caught.events.length > 0);
});

test("traceAsync() awaits the program and includes async events", async () => {
  let { events, result } = await Iroh.traceAsync(
    "async function f() { return await Promise.resolve(42); } f();",
    { events: ["AWAIT"] }
  );
  assert.equal(result, 42);
  assert.equal(events.filter((e) => e.event === "AWAIT").length, 1);
});

test("traceAsync() attaches events to an async rejection", async () => {
  let caught = null;
  try {
    await Iroh.traceAsync(
      "async function f() { await Promise.resolve(); throw new Error('async-boom'); } f();",
      { events: ["AWAIT"] }
    );
  } catch (e) {
    caught = e;
  }
  assert.ok(caught);
  assert.equal(caught.message, "async-boom");
  assert.ok(Array.isArray(caught.events));
  assert.equal(caught.events.filter((e) => e.event === "AWAIT").length, 1);
});

test("traceAsync() rethrows a primitive rejection unchanged", async () => {
  let caught = "not caught";
  try {
    await Iroh.traceAsync(
      "async function f() { await Promise.resolve(); throw 'async-oops'; } f();"
    );
  } catch (e) {
    caught = e;
  }
  assert.equal(caught, "async-oops");
});

// Item-6 extension (Track A follow-on): the primitives themselves
// ran the traced program in-process with no stdout redirect, so a
// library caller's stdout took the program's prints raw — the
// analyze/scan entry points were fixed first, and the guard now
// lives in trace()/traceAsync() too (withProgramOutputOnStderr /
// withProgramOutputOnStderrAsync in src/utils.js). Fails on the
// old code (both marks captured on stdout) and passes on the
// fixed one (nothing on stdout, both marks on stderr, streams
// restored afterwards).
test("trace() keeps the traced program's prints off the caller's stdout", () => {
  let origOut = process.stdout.write;
  let origErr = process.stderr.write;
  let origLog = console.log;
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
    out = Iroh.trace(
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
  assert.equal(console.log, origLog, "console methods are restored after the run");
  assert.equal(process.stdout.write, origOut, "stdout.write is restored after the run");
});

test("traceAsync() keeps the traced program's prints off the caller's stdout", async () => {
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
    out = await Iroh.traceAsync(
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
  assert.equal(process.stdout.write, origOut, "stdout.write is restored after the run settles");
});

// Live Test #1 defect D1: fs.writeSync(1, …) / fs.write(1, …)
// write to the raw descriptor, bypassing BOTH library redirect
// layers (the console swap and the process.stdout.write swap), so
// code running in-process during a traced run could still reach
// the library caller's stdout. The CLI's guard rewrites fd 1 to
// fd 2 in fs.writeSync / fs.write; the library guard
// (swapProgramOutputToStderr in src/utils.js) now does the same.
// The JS-level stream capture used by the tests above cannot see
// a raw-fd write, so this test spawns a child (the cli.test.js
// idiom): the child fires the fs writes from its onEvent hook —
// which runs inside the guarded window — for both trace() and
// traceAsync(), and reports on stderr whether fs was restored.
// Fails on the old dist (the MARK lines land on the child's
// stdout) and passes on the fixed one (all marks on stderr,
// fs.writeSync / fs.write restored afterwards).

test("trace()/traceAsync() keep fd-1 fs writes off the caller's stdout", () => {
  const { spawnSync } = require("node:child_process");
  const fs = require("node:fs");
  const os = require("node:os");
  const path = require("node:path");
  let distPath = path.join(__dirname, "..", "dist", "iroh-node.js");
  let child = [
    `"use strict";`,
    `const fs = require("node:fs");`,
    `const Iroh = require(${JSON.stringify(distPath)});`,
    `const origWriteSync = fs.writeSync;`,
    `const origWrite = fs.write;`,
    `let syncWrote = false;`,
    `let out = Iroh.trace("let x = 1; x;", { onEvent: () => {`,
    `  if (syncWrote) return;`,
    `  syncWrote = true;`,
    `  fs.writeSync(1, "MARK_SYNC_WRITESYNC\\n");`,
    `  fs.write(1, "MARK_SYNC_WRITE\\n", () => {});`,
    `} });`,
    `let asyncWrote = false;`,
    `Iroh.traceAsync("let y = 2; y;", { onEvent: () => {`,
    `  if (asyncWrote) return;`,
    `  asyncWrote = true;`,
    `  fs.writeSync(1, "MARK_ASYNC_WRITESYNC\\n");`,
    `  fs.write(1, "MARK_ASYNC_WRITE\\n", () => {});`,
    `} }).then((out2) => {`,
    `  setTimeout(() => {`,
    `    process.stderr.write("restored=" + (fs.writeSync === origWriteSync && fs.write === origWrite) + " results=" + out.result + "," + out2.result + "\\n");`,
    `  }, 300);`,
    `});`,
    ``,
  ].join("\n");
  let tmp = path.join(os.tmpdir(), "iroh-trace-fd1-" + Date.now() + ".js");
  fs.writeFileSync(tmp, child);
  try {
    let proc = spawnSync(process.execPath, [tmp], { encoding: "utf8" });
    assert.equal(proc.status, 0, "stderr: " + proc.stderr.slice(0, 300));
    assert.ok(!proc.stdout.includes("MARK_"), "no fd-1 fs write may reach the caller's stdout, got: " + proc.stdout.slice(0, 200));
    let marks = ["MARK_SYNC_WRITESYNC", "MARK_SYNC_WRITE", "MARK_ASYNC_WRITESYNC", "MARK_ASYNC_WRITE"];
    for (let ii = 0; ii < marks.length; ++ii) {
      assert.ok(proc.stderr.includes(marks[ii]), marks[ii] + " goes to stderr");
    }
    assert.ok(proc.stderr.includes("restored=true"), "fs.writeSync / fs.write are restored after the runs");
    assert.ok(proc.stderr.includes("results=1,2"), "both traces return their results");
  } finally {
    fs.unlinkSync(tmp);
  }
});

// The module entry points ran with NO stdout guard at all:
// traceModule executed the program unguarded, and analyzeModule /
// scanModule inherit whatever traceModule does by routing through
// it. A traced module is a real .mjs file with full Node access,
// so its console.log, its process.stdout.write and even
// fs.writeSync(1, …) through its own node:fs import (default or
// named) all landed on the library caller's stdout raw (Live Test
// #1 follow-up — the script entry points got the guard in round
// 3.1, the modules never did). Same spawnSync child idiom as the
// fd-1 test above: JS-level stream capture cannot see raw-fd
// writes. Fails on the old dist (every MARK lands on the child's
// stdout) and passes on the fixed one (all marks on stderr,
// console/fs restored afterwards).

test("traceModule()/analyzeModule()/scanModule() keep module prints off the caller's stdout", () => {
  const { spawnSync } = require("node:child_process");
  const fs = require("node:fs");
  const os = require("node:os");
  const path = require("node:path");
  let distPath = path.join(__dirname, "..", "dist", "iroh-node.js");
  let child = [
    `"use strict";`,
    `const fs = require("node:fs");`,
    `const Iroh = require(${JSON.stringify(distPath)});`,
    `const origWriteSync = fs.writeSync;`,
    `const origWrite = fs.write;`,
    `const origLog = console.log;`,
    `function modCode(tag) {`,
    `  return [`,
    `    'import fs from "node:fs";',`,
    `    'import { writeSync as namedWriteSync } from "node:fs";',`,
    `    'console.log("MARK_' + tag + '_CONSOLE");',`,
    `    'process.stdout.write("MARK_' + tag + '_WRITE");',`,
    `    'fs.writeSync(1, "MARK_' + tag + '_FD1");',`,
    `    'namedWriteSync(1, "MARK_' + tag + '_NAMED");',`,
    `    "export const x = 1;",`,
    `  ].join("\\n");`,
    `}`,
    `Iroh.traceModule(modCode("TM"))`,
    `  .then(() => Iroh.analyzeModule(modCode("AM")))`,
    `  .then(() => Iroh.scanModule(modCode("SM")))`,
    `  .then(() => {`,
    `    setTimeout(() => {`,
    `      process.stderr.write("restored=" + (fs.writeSync === origWriteSync && fs.write === origWrite && console.log === origLog) + "\\n");`,
    `    }, 300);`,
    `  }, (e) => {`,
    `    process.stderr.write("child error: " + (e && e.message) + "\\n");`,
    `    process.exitCode = 1;`,
    `  });`,
    ``,
  ].join("\n");
  let tmp = path.join(os.tmpdir(), "iroh-module-guard-" + Date.now() + ".js");
  fs.writeFileSync(tmp, child);
  try {
    let proc = spawnSync(process.execPath, [tmp], { encoding: "utf8" });
    assert.equal(proc.status, 0, "stderr: " + proc.stderr.slice(0, 300));
    assert.ok(!proc.stdout.includes("MARK_"), "no module print may reach the caller's stdout, got: " + proc.stdout.slice(0, 200));
    let tags = ["TM", "AM", "SM"];
    let routes = ["CONSOLE", "WRITE", "FD1", "NAMED"];
    for (let ti = 0; ti < tags.length; ++ti) {
      for (let ri = 0; ri < routes.length; ++ri) {
        let mark = "MARK_" + tags[ti] + "_" + routes[ri];
        assert.ok(proc.stderr.includes(mark), mark + " goes to stderr");
      }
    }
    assert.ok(proc.stderr.includes("restored=true"), "console.log / fs.writeSync / fs.write are restored after the runs");
  } finally {
    fs.unlinkSync(tmp);
  }
});

// directModule() shared the import half with traceModule() but
// not the guard: the director family's module entry point ran the
// module bare, so its console.log, process.stdout.write and
// fs.writeSync(1, …) (default or named node:fs import) all landed
// on the library caller's stdout raw — the same hole the module
// test above closed for traceModule/analyzeModule/scanModule,
// one family over (flagged in that job, fixed here). The import
// now runs inside withProgramOutputOnStderrAsync in direct.js.
// Same spawnSync child idiom: JS-level stream capture cannot see
// raw-fd writes. Fails on the old dist (every MARK on the child's
// stdout) and passes on the fixed one (all marks on stderr,
// console/fs restored afterwards, the directed record intact).

test("directModule() keeps module prints off the caller's stdout", () => {
  const { spawnSync } = require("node:child_process");
  const fs = require("node:fs");
  const os = require("node:os");
  const path = require("node:path");
  let distPath = path.join(__dirname, "..", "dist", "iroh-node.js");
  let child = [
    `"use strict";`,
    `const fs = require("node:fs");`,
    `const Iroh = require(${JSON.stringify(distPath)});`,
    `const origWriteSync = fs.writeSync;`,
    `const origWrite = fs.write;`,
    `const origLog = console.log;`,
    `let code = [`,
    `  'import fs from "node:fs";',`,
    `  'import { writeSync as namedWriteSync } from "node:fs";',`,
    `  'console.log("MARK_DM_CONSOLE");',`,
    `  'process.stdout.write("MARK_DM_WRITE");',`,
    `  'fs.writeSync(1, "MARK_DM_FD1");',`,
    `  'namedWriteSync(1, "MARK_DM_NAMED");',`,
    `  "export const x = 1;",`,
    `].join("\\n");`,
    `Iroh.directModule(code, null).then((out) => {`,
    `  setTimeout(() => {`,
    `    process.stderr.write("restored=" + (fs.writeSync === origWriteSync && fs.write === origWrite && console.log === origLog) + " result.x=" + (out.result && out.result.x) + "\\n");`,
    `  }, 300);`,
    `}, (e) => {`,
    `  process.stderr.write("child error: " + (e && e.message) + "\\n");`,
    `  process.exitCode = 1;`,
    `});`,
    ``,
  ].join("\n");
  let tmp = path.join(os.tmpdir(), "iroh-direct-guard-" + Date.now() + ".js");
  fs.writeFileSync(tmp, child);
  try {
    let proc = spawnSync(process.execPath, [tmp], { encoding: "utf8" });
    assert.equal(proc.status, 0, "stderr: " + proc.stderr.slice(0, 300));
    assert.ok(!proc.stdout.includes("MARK_"), "no module print may reach the caller's stdout, got: " + proc.stdout.slice(0, 200));
    let routes = ["CONSOLE", "WRITE", "FD1", "NAMED"];
    for (let ri = 0; ri < routes.length; ++ri) {
      let mark = "MARK_DM_" + routes[ri];
      assert.ok(proc.stderr.includes(mark), mark + " goes to stderr");
    }
    assert.ok(proc.stderr.includes("restored=true"), "console.log / fs.writeSync / fs.write are restored after the run");
    assert.ok(proc.stderr.includes("result.x=1"), "the directed record still carries the module namespace");
  } finally {
    fs.unlinkSync(tmp);
  }
});

test("trace() with an empty events list collects nothing but still runs", () => {
  let { events, result } = Iroh.trace("let x = 1 + 1; x;", { events: [] });
  assert.deepEqual(events, []);
  assert.equal(result, 2);
});

test("trace() returns the completion value of a trailing bare block", () => {
  // Was undefined before the patcher learned to look inside blocks.
  assert.equal(Iroh.trace("{ 1; }").result, 1);
  assert.equal(Iroh.trace("{ { 2; } }").result, 2);
  assert.equal(Iroh.trace("let x = 1; { x + 1; }").result, 2);
  assert.equal(Iroh.trace("{ let y = 1; }").result, undefined);
  // Pre-existing looseness, kept: the last expression statement wins
  // even when a declaration follows it.
  assert.equal(Iroh.trace("let a = 5; a; let b = 1;").result, 5);
});

test("trace() lets a program declare its own top-level Iroh", () => {
  // The Function parameter is named Iroh, so a program declaring its
  // own Iroh used to fail with "Identifier 'Iroh' has already been
  // declared". The fallback retries with the instance under $$Iroh.
  let { result } = Iroh.trace("const Iroh = 5; Iroh;");
  assert.equal(result, 5);
});

test("trace() rethrows primitive values unchanged", () => {
  assert.throws(() => Iroh.trace("throw 'oops';"), (e) => e === "oops");
  assert.throws(() => Iroh.trace("throw 42;"), (e) => e === 42);
  assert.throws(() => Iroh.trace("throw null;"), (e) => e === null);
});

test("trace() passes stageOptions to the Stage", (t) => {
  skipIfMissing(t, "usingDeclarations");
  // `using` needs the latest parser: with ecmaVersion 2022 it is a
  // parse error, with the default it traces.
  let code = "function f() { using x = { [Symbol.dispose]() {} }; return 1; } f();";
  assert.throws(
    () => Iroh.trace(code, { stageOptions: { ecmaVersion: 2022 } }),
    { name: "SyntaxError" }
  );
  let { result } = Iroh.trace(code);
  assert.equal(result, 1);
});

test("traceAsync() accepts top-level await in scripts", async () => {
  // The whole program is one awaited expression.
  let { events, result } = await Iroh.traceAsync("await Promise.resolve(42);", {
    events: ["AWAIT"],
  });
  assert.equal(result, 42);
  assert.equal(events.filter((e) => e.event === "AWAIT").length, 1);
});

test("traceAsync() awaits top-level values before using them", async () => {
  let { result } = await Iroh.traceAsync(
    "let x = await Promise.resolve(40); let y = await Promise.resolve(2); x + y;"
  );
  assert.equal(result, 42);
});

test("trace() rejects top-level await with a pointer at traceAsync()", () => {
  assert.throws(
    () => Iroh.trace("await Promise.resolve(42);"),
    /traceAsync/
  );
});

test("traceAsync() lets a top-level-await program declare its own Iroh", async () => {
  // Both retries at once: async wrapper + $$Iroh fallback.
  let { result } = await Iroh.traceAsync("const Iroh = 5; await Promise.resolve(Iroh);");
  assert.equal(result, 5);
});

test("eventToJSON matches the shape trace() returns", () => {
  let stage = new Iroh.Stage("let x = 1;");
  let line = null;
  stage.addListener(Iroh.VAR).on("before", (e) => {
    line = Iroh.eventToJSON(e, "before");
  });
  eval(stage.script);
  assert.equal(line.type, "event");
  assert.equal(line.category, "VAR");
  assert.equal(line.trigger, "before");
  assert.equal(typeof line.hash, "number");
});

test("trace() with maxEvents stops a runaway and attaches the partial events", () => {
  let err = null;
  try {
    Iroh.trace("let i = 0; while (true) { i++; } i;", { maxEvents: 100 });
  } catch (e) {
    err = e;
  }
  assert.ok(err instanceof Error, "the run stops with an error");
  assert.match(err.message, /maxEvents \(100\)/);
  assert.ok(Array.isArray(err.events), "the partial events ride on the error");
  assert.ok(err.events.length > 100, "the event that tripped the cap is recorded");
  assert.ok(err.events.length < 200, "the run stops promptly, it does not run on");
});

test("trace() with maxEvents not reached returns normally", () => {
  let { events, result } = Iroh.trace("let x = 1; x;", { maxEvents: 1000 });
  assert.equal(result, 1);
  assert.ok(events.length > 0 && events.length <= 1000);
});

test("trace() with a bad maxEvents throws a clear error before running", () => {
  assert.throws(() => Iroh.trace("let x = 1; x;", { maxEvents: 0 }), /positive integer/);
  assert.throws(() => Iroh.trace("let x = 1; x;", { maxEvents: -5 }), /positive integer/);
  assert.throws(() => Iroh.trace("let x = 1; x;", { maxEvents: 1.5 }), /positive integer/);
  assert.throws(() => Iroh.trace("let x = 1; x;", { maxEvents: "100" }), /positive integer/);
});

test("trace() handles optional catch binding (catch without a parameter)", () => {
  // Self-scan finding (26 Nov 2026): STAGE3.CatchClause walked
  // `node.param` with no guard, and `catch {}` has param null — the
  // whole trace threw. integrations/bridge.cjs uses `catch {}`.
  let { events, result } = Iroh.trace(
    `let caught = false;\ntry { throw new Error("x"); } catch { caught = true; }\ncaught;`
  );
  assert.equal(result, true);
  assert.ok(events.length > 0);
});

test("trace() instruments try/catch inside finally exactly once", () => {
  // Self-scan round 3: STAGE3.FinalClause re-walked the finalizer
  // after BlockStatement had already walked the whole try, so an
  // inner try/catch got a second ENTER/LEAVE pair — TRY_ENTER 3
  // instead of 2, CATCH_ENTER 2 instead of 1.
  function counts(code) {
    let { events } = Iroh.trace(code);
    return {
      tryEnter: events.filter((e) => e.event === "TRY_ENTER").length,
      catchEnter: events.filter((e) => e.event === "CATCH_ENTER").length,
    };
  }
  assert.deepEqual(
    counts(`try { throw new Error("x"); } catch (e) { }`),
    { tryEnter: 1, catchEnter: 1 }
  );
  assert.deepEqual(
    counts(`try {} catch (e) {} finally { try { throw new Error("inner"); } catch (e2) {} }`),
    { tryEnter: 2, catchEnter: 1 }
  );
  // Nested finally-in-finally: one ENTER per try, one per catch fired.
  assert.deepEqual(
    counts(`try {} catch (e) {} finally { try {} catch (e2) {} finally { try { throw new Error("deep"); } catch (e3) {} } }`),
    { tryEnter: 3, catchEnter: 1 }
  );
});

test("trace() instruments a switch inside finally exactly once", () => {
  // Same double-walk as the try/catch case: a lone switch in a
  // finalizer used to fire SWITCH_ENTER twice.
  function switchCount(code) {
    let { events } = Iroh.trace(code);
    return events.filter((e) => e.event === "SWITCH_ENTER").length;
  }
  assert.equal(switchCount(`let s = 1; switch (s) { case 1: break; }`), 1);
  assert.equal(
    switchCount(`let s = 1; try {} catch (e) {} finally { switch (s) { case 1: break; } }`),
    1
  );
});
// Self-scan round 3, Bug 5: safeValue() read `.then` unguarded and
// called Object.keys() outside the per-key try, so a traced program
// that merely passed along an object with a throwing `then` getter —
// or a Proxy whose ownKeys trap throws — aborted the whole trace
// with the user object's error, even though the program never read
// `.then` or enumerated the object. Both tests fail on the old dist
// (throwing "getter boom" / "keys boom") and pass on the fixed one
// (the trace completes and the argument serializes as
// "[Unserializable]").

test("trace() survives an argument whose then getter throws", () => {
  let { events, result } = Iroh.trace(
    `function f(o) { return 1; }\n` +
    `let bad = { get then() { throw new Error("getter boom"); } };\n` +
    `f(bad);`,
    { events: ["CALL"] }
  );
  assert.equal(result, 1);
  assert.ok(events.length > 0);
  let call = events.find((e) => e.event === "FUNCTION_CALL");
  assert.deepEqual(call.arguments, ["[Unserializable]"]);
});

test("trace() survives an argument Proxy whose ownKeys trap throws", () => {
  let { events, result } = Iroh.trace(
    `function f(o) { return 2; }\n` +
    `let p = new Proxy({}, { ownKeys() { throw new Error("keys boom"); } });\n` +
    `f(p);`,
    { events: ["CALL"] }
  );
  assert.equal(result, 2);
  assert.ok(events.length > 0);
  let call = events.find((e) => e.event === "FUNCTION_CALL");
  assert.deepEqual(call.arguments, ["[Unserializable]"]);
});

// Self-scan round 3, Bug 7: STAGE1.VariableDeclaration read
// `decl.id.name` with no handling for ObjectPattern/ArrayPattern
// ids, so `let {a} = {a: 42}; const [x] = [7];` emitted two
// VAR_DECLARE/VAR_INIT events named "undefined" (carrying the whole
// RHS as the value) and the real bindings never appeared. The
// program result was correct (49) — event fidelity only. Fails on
// the old dist (names ["undefined", "undefined"]) and passes on the
// fixed one (names a and x, values 42 and 7).

test("trace() reports destructuring bindings by name, not 'undefined'", () => {
  let { events, result } = Iroh.trace(
    `let {a} = {a: 42}; const [x] = [7]; a + x;`,
    { events: ["VAR"] }
  );
  assert.equal(result, 49);
  let declares = events.filter((e) => e.event === "VAR_DECLARE").map((e) => e.name);
  assert.deepEqual(declares, ["a", "x"]);
  let inits = events.filter((e) => e.event === "VAR_INIT");
  assert.deepEqual(inits.map((e) => e.name), ["a", "x"]);
  assert.deepEqual(inits.map((e) => e.value), [42, 7]);
});

test("trace() reports renamed, defaulted and nested destructuring bindings", () => {
  let { events, result } = Iroh.trace(
    `let {a: b = 5, c} = {c: 3};\n` +
    `let {d: {e}} = {d: {e: 9}};\n` +
    `let [p, , q = 8, ...r] = [1, 2];\n` +
    `b + c + e + p + q + r.length;`,
    { events: ["VAR"] }
  );
  assert.equal(result, 8 + 9 + 1 + 8 + 0);
  let inits = events.filter((e) => e.event === "VAR_INIT");
  assert.deepEqual(inits.map((e) => e.name), ["b", "c", "e", "p", "q", "r"]);
  assert.deepEqual(inits.map((e) => e.value), [5, 3, 9, 1, 8, []]);
  assert.ok(events.every((e) => e.name !== "undefined"));
});

test("trace() evaluates a destructuring init exactly once", () => {
  let { events, result } = Iroh.trace(
    `let n = 0;\n` +
    `function mk() { n++; return {a: n, b: n}; }\n` +
    `let {a} = mk();\n` +
    `let {b} = mk();\n` +
    `a * 10 + b + n;`,
    { events: ["VAR"] }
  );
  // One mk() call per declaration: n ends at 2, a is 1, b is 2.
  assert.equal(result, 14);
  let inits = events.filter((e) => e.event === "VAR_INIT");
  assert.deepEqual(inits.map((e) => e.value), [0, 1, 2]);
});

// Self-scan round 3.1, item 4a: `for (let {a} of …)` emitted no
// VAR_DECLARE at all — STAGE1.ForOfStatement marks the loop head
// magic and walks on, so the destructuring declaration never reaches
// the Fix C path in VariableDeclaration (and there is no "undefined"
// either, because no DECLARE fires). The loop still runs correctly
// (result 10) — event fidelity only. Fails on the old dist (no VAR
// events for a/x/y) and passes on the fixed one (one DECLARE+INIT
// per binding per iteration, with the iteration's values).

test("trace() reports destructured for-of bindings per iteration", () => {
  let { events, result } = Iroh.trace(
    `let total = 0;\n` +
    `for (let {a} of [{a: 1}, {a: 2}]) { total += a; }\n` +
    `for (let [x, y] of [[3, 4]]) { total += x + y; }\n` +
    `total;`,
    { events: ["VAR"] }
  );
  assert.equal(result, 10);
  let inits = events.filter((e) => e.event === "VAR_INIT" && e.name !== "total");
  assert.deepEqual(inits.map((e) => e.name), ["a", "a", "x", "y"]);
  assert.deepEqual(inits.map((e) => e.value), [1, 2, 3, 4]);
  let declares = events.filter((e) => e.event === "VAR_DECLARE" && e.name !== "total");
  assert.deepEqual(declares.map((e) => e.name), ["a", "a", "x", "y"]);
  assert.ok(events.every((e) => e.name !== "undefined"));
});

// Self-scan round 3.1, item 4b: object rest (`...rest`) got a
// DECLARE only — patternBindingValue had no value expression for
// it, so no VAR_INIT fired and the collected value never appeared
// in the trace. Fails on the old dist (no VAR_INIT for rest/rest2/
// inner) and passes on the fixed one (each rest binding gets a
// VAR_INIT carrying the object minus the destructured keys). The
// mk() counter also pins the Fix C property: the RHS is still
// evaluated exactly once per declaration.

test("trace() reports the collected value for object rest bindings", () => {
  let { events, result } = Iroh.trace(
    `let n = 0;\n` +
    `function mk() { n++; return {a: 1, b: 2, c: 3}; }\n` +
    `let {a, ...rest} = mk();\n` +
    `let {d: renamed, ...rest2} = {d: 4, e: 5};\n` +
    `let {f: {g, ...inner}} = {f: {g: 6, h: 7}, i: 8};\n` +
    `n + a + rest.b + rest.c + renamed + rest2.e + g + inner.h;`,
    { events: ["VAR"] }
  );
  // n=1 (mk called once), a=1, b=2, c=3, renamed=4, e=5, g=6, h=7.
  assert.equal(result, 29);
  let restInit = events.find((e) => e.event === "VAR_INIT" && e.name === "rest");
  assert.ok(restInit);
  assert.deepEqual(restInit.value, { b: 2, c: 3 });
  let rest2Init = events.find((e) => e.event === "VAR_INIT" && e.name === "rest2");
  assert.ok(rest2Init);
  assert.deepEqual(rest2Init.value, { e: 5 });
  let innerInit = events.find((e) => e.event === "VAR_INIT" && e.name === "inner");
  assert.ok(innerInit);
  assert.deepEqual(innerInit.value, { h: 7 });
});

// Self-scan round 3.1 follow-ups, closed in the Track A round:
// (1) for-in destructuring was silent — STAGE1.ForInStatement
// marked the head magic and walked on without the binding
// collection ForOfStatement got in 3.1, so `for (let {a} in …)`
// emitted no VAR events at all. Both loop handlers now share the
// collection/wrap helpers. Fails on the old dist (no VAR_INIT for
// n) and passes on the fixed one (one DECLARE+INIT per binding per
// iteration, with the iteration's values).

test("trace() reports destructured for-in bindings per iteration", () => {
  let { events, result } = Iroh.trace(
    `let seen = [];\n` +
    `for (let {length: n} in {hello: 1, hi: 2}) { seen.push(n); }\n` +
    `for (let [c] in {xy: 1}) { seen.push(c); }\n` +
    `seen.join(",");`,
    { events: ["VAR"] }
  );
  assert.equal(result, "5,2,x");
  let inits = events.filter((e) => e.event === "VAR_INIT" && (e.name === "n" || e.name === "c"));
  assert.deepEqual(inits.map((e) => e.name), ["n", "n", "c"]);
  assert.deepEqual(inits.map((e) => e.value), [5, 2, "x"]);
  let declares = events.filter((e) => e.event === "VAR_DECLARE" && (e.name === "n" || e.name === "c"));
  assert.deepEqual(declares.map((e) => e.name), ["n", "n", "c"]);
  assert.ok(events.every((e) => e.name !== "undefined"));
});

// (3) Assignment-pattern loop heads (`for ({a} of …)`, no
// declaration) were silent: loopHeadBindings collected only
// VariableDeclaration heads, so the bindings changed every
// iteration with no VAR event — while the declared form reported
// DECLARE+INIT per iteration. The collection now accepts a bare
// pattern head too (the language destructures the iteration value
// before the body either way).

test("trace() reports assignment-pattern for-of/for-in bindings per iteration", () => {
  let { events, result } = Iroh.trace(
    `let a = 0;\n` +
    `for ({a} of [{a: 1}, {a: 2}]) {}\n` +
    `a;`,
    { events: ["VAR"] }
  );
  assert.equal(result, 2);
  let inits = events.filter((e) => e.event === "VAR_INIT" && e.name === "a");
  assert.deepEqual(inits.map((e) => e.value), [0, 1, 2]);
  let declares = events.filter((e) => e.event === "VAR_DECLARE" && e.name === "a");
  assert.equal(declares.length, 3);
  // Array-pattern head, two bindings.
  let r2 = Iroh.trace(
    `let x = 0; let y = 0;\n` +
    `for ([x, y] of [[1, 2], [3, 4]]) {}\n` +
    `x + y;`,
    { events: ["VAR"] }
  );
  assert.equal(r2.result, 7);
  let xi = r2.events.filter((e) => e.event === "VAR_INIT" && e.name === "x");
  assert.deepEqual(xi.map((e) => e.value), [0, 1, 3]);
  // For-in assignment-pattern head.
  let r3 = Iroh.trace(
    `let k = ""; let o = {p: 1};\n` +
    `for ({k} in o) {}\n` +
    `k;`,
    { events: ["VAR"] }
  );
  let ki = r3.events.filter((e) => e.event === "VAR_INIT" && e.name === "k");
  assert.equal(ki.length, 2); // the declaration + one iteration
});

// (2) Nested defaults clobbered the reported VAR_INIT value: a
// binding keeps ONE fallback slot, and the outer AssignmentPattern
// overwrote the inner one's, so `let {a: {b = 2} = {}} = {a: {}}`
// reported b's VAR_INIT as undefined (the outer default applied at
// the wrong level) even though the program bound b to 2. Bindings
// now keep a list of guards, one per wrapping default, each
// applied at the level it guards. Fails on the old dist (b
// reported undefined) and passes on the fixed one (b reported 2).

test("trace() reports the bound value when defaults nest", () => {
  let cases = [
    `let {a: {b = 2} = {}} = {a: {}};`,
    `let {a: {b = 2} = {}} = {};`,
    `let {a: {b = 2} = {b: 9}} = {};`,
    `let {a: {b} = {b: 7}} = {};`,
  ];
  let expected = [2, 2, 9, 7];
  for (let ii = 0; ii < cases.length; ++ii) {
    let { events, result } = Iroh.trace(cases[ii] + `\nb;`, { events: ["VAR"] });
    assert.equal(result, expected[ii], cases[ii]);
    let init = events.find((e) => e.event === "VAR_INIT" && e.name === "b");
    assert.ok(init, cases[ii]);
    assert.equal(init.value, expected[ii], cases[ii]);
  }
});

// Live Test #1 defect D2: the reported value for a destructuring
// default was computed with a `??` wrap, but JS defaults fire only
// on `undefined` — `??` also fires on `null`, so
// `let {a = 1} = {a: null}` reported VAR_INIT 1 while the program
// bound `null`. The guard now substitutes the default only when
// the guarded value is `undefined`. A VAR_INIT whose value is
// `null` carries no `value` field at all (eventToJSON omits
// null-valued fields — the same shape a plain `let a = null`
// reports), so the reported value below reads the field when
// present and `null` when absent. Fails on the old dist (the null
// cases report the default) and passes on the fixed one.

test("trace() reports null, not the default, when a destructured value is null", () => {
  let cases = [
    [`let {a = 1} = {a: null};`, "a", null],
    [`let {a = 1} = {a: undefined};`, "a", 1],
    [`let {a = 1} = {a: 0};`, "a", 0],
    [`let {a = 1} = {a: false};`, "a", false],
    [`let {a = 1} = {a: ""};`, "a", ""],
    [`let [a = 9] = [null];`, "a", null],
    [`let {a: {b = 2} = {}} = {a: {b: null}};`, "b", null],
    [`let {a = {b: 2}} = {a: null};`, "a", null],
  ];
  for (let ii = 0; ii < cases.length; ++ii) {
    let src = cases[ii][0];
    let name = cases[ii][1];
    let expected = cases[ii][2];
    let { events, result } = Iroh.trace(src + `\n${name};`, { events: ["VAR"] });
    assert.equal(result, expected, src);
    let init = events.find((e) => e.event === "VAR_INIT" && e.name === name);
    assert.ok(init, src);
    let reported = Object.prototype.hasOwnProperty.call(init, "value") ? init.value : null;
    assert.equal(reported, expected, src);
  }
});

// (3) A labeled for-of printed "Assertion failed" to stderr on
// break/continue: helpers.isStatement omitted ForOfStatement, so
// processLabels walked past the loop and pinned the label on the
// body block; resolveBreakFrame then stopped at the BLOCK frame
// and its isBreakableFrameType assert fired. Fails on the old dist
// (the assert prints) and passes on the fixed one (silent, and
// the labelled break/continue still resolve to the loop).

test("trace() of a labeled for-of break/continue prints no assertion", () => {
  let asserted = [];
  let origAssert = console.assert;
  console.assert = (cond, ...rest) => { if (!cond) asserted.push(rest.join(" ")); };
  try {
    let brk = Iroh.trace(
      `let n = 0;\nouter: for (let x of [1, 2, 3]) { if (x === 2) break outer; n += x; }\nn;`
    );
    assert.equal(brk.result, 1);
    let cont = Iroh.trace(
      `let n = 0;\nouter: for (let x of [1, 2, 3]) { if (x === 2) continue outer; n += x; }\nn;`
    );
    assert.equal(cont.result, 4);
  } finally {
    console.assert = origAssert;
  }
  assert.deepEqual(asserted, []);
});

// (4) A computed sibling key was evaluated once per synthetic
// reader: the binding's own VAR_INIT member read and the object
// rest's exclusion delete each re-evaluated it, on top of the
// native destructuring. Computed keys are now evaluated once into
// a per-declaration temp (an extra IIFE argument) shared by every
// synthetic reader, so a traced run evaluates each key exactly
// once more than the untraced run — the minimum for a tracer that
// reports the values. Fails on the old dist (3 calls for one key)
// and passes on the fixed one (2: native + temp).

test("trace() evaluates each computed destructuring key once for its reported values", () => {
  let pre =
    `let calls = 0;\n` +
    `function k() { calls++; return "a"; }\n`;
  let one = Iroh.trace(pre + `let {[k()]: a, ...rest} = {a: 1, b: 2};\ncalls;`, { events: ["VAR"] });
  assert.equal(one.result, 2);
  let restInit = one.events.find((e) => e.event === "VAR_INIT" && e.name === "rest");
  assert.ok(restInit);
  assert.deepEqual(restInit.value, { b: 2 });
  let two = Iroh.trace(pre + `let {[k()]: a, [k()]: c, ...rest} = {a: 1, b: 2};\ncalls;`, { events: ["VAR"] });
  assert.equal(two.result, 4);
});

// Self-scan round 3.1, item 5: safeValue() read `value instanceof
// Error` unguarded, so a Proxy with a throwing getPrototypeOf trap
// aborted the whole trace even though the traced program merely
// passed the object along — and, where the throw was caught one
// level up (an arguments array), it collapsed the whole array to
// the string "[Unserializable]" instead of serializing the one bad
// element. Both tests fail on the old dist (the first throws
// "proto boom", the second reports arguments "[Unserializable]")
// and pass on the fixed one.

test("trace() survives a Proxy whose getPrototypeOf trap throws", () => {
  let { events, result } = Iroh.trace(
    `let p = new Proxy({}, { getPrototypeOf() { throw new Error("proto boom"); } });\n` +
    `1;`,
    { events: ["VAR"] }
  );
  assert.equal(result, 1);
  let init = events.find((e) => e.event === "VAR_INIT" && e.name === "p");
  assert.ok(init);
  assert.equal(init.value, "[Unserializable]");
});

test("trace() keeps the arguments array when one argument's getPrototypeOf trap throws", () => {
  let { events, result } = Iroh.trace(
    `function f(o) { return 4; }\n` +
    `let p = new Proxy({}, { getPrototypeOf() { throw new Error("proto boom"); } });\n` +
    `f(p);`,
    { events: ["CALL"] }
  );
  assert.equal(result, 4);
  assert.ok(events.length > 0);
  let call = events.find((e) => e.event === "FUNCTION_CALL");
  assert.deepEqual(call.arguments, ["[Unserializable]"]);
});
