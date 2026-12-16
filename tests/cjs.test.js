// Tests for CommonJS tracing: Iroh.trace() / traceAsync() with
// options.commonjs, and the CLI's .cjs / --cjs routing. Before this,
// a CommonJS entry died with "require is not defined" in both script
// and module mode — the runner provided none of the five CommonJS
// bindings. The fixtures are written to a temp directory per test so
// __filename/__dirname and relative require() have real paths to
// resolve against.
"use strict";

const { test } = require("node:test");
const assert = require("node:assert/strict");
const { spawnSync } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const Iroh = require("../dist/iroh-node.js");

const CLI = path.join(__dirname, "..", "cli", "iroh.js");

// Write `files` ({ name: source }) into a fresh temp directory and
// return its path. Callers remove it with fs.rmSync in a finally.
function fixtureDir(files) {
  let dir = fs.mkdtempSync(path.join(os.tmpdir(), "iroh-cjs-"));
  for (let name of Object.keys(files)) {
    fs.writeFileSync(path.join(dir, name), files[name], "utf8");
  }
  return dir;
}

function cleanup(dir) {
  fs.rmSync(dir, { recursive: true, force: true });
}

test("trace() with commonjs: builtin require, module.exports is the result, events recorded", () => {
  let dir = fixtureDir({
    "main.cjs": [
      'const path = require("node:path");',
      'module.exports = { joined: path.join("a", "b"), n: 3 };',
    ].join("\n"),
  });
  try {
    let file = path.join(dir, "main.cjs");
    let { events, result } = Iroh.trace(fs.readFileSync(file, "utf8"), {
      commonjs: true,
      filename: file,
    });
    assert.deepEqual(result, { joined: path.join("a", "b"), n: 3 });
    assert.ok(events.length > 0);
    assert.ok(events.every((e) => e.type === "event"));
    assert.ok(events.some((e) => e.event === "FUNCTION_CALL"));
  } finally {
    cleanup(dir);
  }
});

test("trace() with commonjs: relative require resolves against the fixture's own directory", () => {
  let dir = fixtureDir({
    "sibling.js": "module.exports = { n: 41 };\n",
    "main.cjs": [
      'const sibling = require("./sibling.js");',
      "module.exports = sibling.n + 1;",
    ].join("\n"),
  });
  try {
    let file = path.join(dir, "main.cjs");
    let { result } = Iroh.trace(fs.readFileSync(file, "utf8"), {
      commonjs: true,
      filename: file,
    });
    assert.equal(result, 42);
  } finally {
    cleanup(dir);
  }
});

test("trace() with commonjs: lazy require inside a function works", () => {
  let dir = fixtureDir({
    "main.cjs": [
      "function load() { return require(\"node:os\").platform(); }",
      "module.exports = load();",
    ].join("\n"),
  });
  try {
    let file = path.join(dir, "main.cjs");
    let { result } = Iroh.trace(fs.readFileSync(file, "utf8"), {
      commonjs: true,
      filename: file,
    });
    assert.equal(result, os.platform());
  } finally {
    cleanup(dir);
  }
});

test("trace() with commonjs: __filename and __dirname are the real paths", () => {
  let dir = fixtureDir({
    "main.cjs": "module.exports = { f: __filename, d: __dirname };\n",
  });
  try {
    let file = path.join(dir, "main.cjs");
    let { result } = Iroh.trace(fs.readFileSync(file, "utf8"), {
      commonjs: true,
      filename: file,
    });
    assert.deepEqual(result, { f: file, d: dir });
  } finally {
    cleanup(dir);
  }
});

test("trace() with commonjs: Node semantics — sloppy mode and top-level this === module.exports", () => {
  let dir = fixtureDir({
    "main.cjs": [
      "leaked = 40;",
      "this.answer = leaked + 2;",
    ].join("\n"),
  });
  try {
    let file = path.join(dir, "main.cjs");
    let { result } = Iroh.trace(fs.readFileSync(file, "utf8"), {
      commonjs: true,
      filename: file,
    });
    assert.deepEqual(result, { answer: 42 });
    // The sloppy assignment went to the global, as under Node;
    // remove it so it cannot leak into another test.
    delete globalThis.leaked;
  } finally {
    cleanup(dir);
  }
});

test("trace() with commonjs: a program declaring its own Iroh still traces", () => {
  let dir = fixtureDir({
    "main.cjs": "const Iroh = 5;\nmodule.exports = Iroh;\n",
  });
  try {
    let file = path.join(dir, "main.cjs");
    let { result } = Iroh.trace(fs.readFileSync(file, "utf8"), {
      commonjs: true,
      filename: file,
    });
    assert.equal(result, 5);
  } finally {
    cleanup(dir);
  }
});

test("traceAsync() with commonjs: top-level await composes with the bindings", async () => {
  let dir = fixtureDir({
    "main.cjs": [
      'const os = require("node:os");',
      "await Promise.resolve();",
      "module.exports = os.platform();",
    ].join("\n"),
  });
  try {
    let file = path.join(dir, "main.cjs");
    let { events, result } = await Iroh.traceAsync(fs.readFileSync(file, "utf8"), {
      commonjs: true,
      filename: file,
    });
    assert.equal(result, os.platform());
    assert.ok(events.length > 0);
  } finally {
    cleanup(dir);
  }
});

test("traceAsync() with commonjs: an exported promise resolves to the result", async () => {
  let dir = fixtureDir({
    "main.cjs": "module.exports = (async () => { await Promise.resolve(); return 99; })();\n",
  });
  try {
    let file = path.join(dir, "main.cjs");
    let { result } = await Iroh.traceAsync(fs.readFileSync(file, "utf8"), {
      commonjs: true,
      filename: file,
    });
    assert.equal(result, 99);
  } finally {
    cleanup(dir);
  }
});

test("regression guard: a plain script declaring its own module/require is unchanged without commonjs", async () => {
  let code = [
    "let module = { exports: 5 };",
    'let require = (s) => s.length;',
    'module.exports + require("abcd");',
  ].join("\n");
  let syncOut = Iroh.trace(code);
  assert.equal(syncOut.result, 9);
  let asyncOut = await Iroh.traceAsync(code);
  assert.equal(asyncOut.result, 9);
  // And without the option, require is still not provided for free:
  assert.throws(() => Iroh.trace('require("node:os");'), /require is not defined/);
});

test("commonjs without filename is the defined error, sync and async", async () => {
  assert.throws(
    () => Iroh.trace("module.exports = 1;", { commonjs: true }),
    /options\.commonjs requires options\.filename/
  );
  await assert.rejects(
    Iroh.traceAsync("module.exports = 1;", { commonjs: true }),
    /options\.commonjs requires options\.filename/
  );
});

function runCliFile(file, args) {
  let proc = spawnSync(process.execPath, [CLI, file, ...(args || [])], {
    encoding: "utf8",
  });
  let lines = proc.stdout
    .split("\n")
    .filter(Boolean)
    .map((line) => JSON.parse(line));
  return { proc, lines };
}

test("CLI: a .cjs file routes to CommonJS tracing automatically", () => {
  let dir = fixtureDir({
    "sibling.js": "module.exports = { n: 41 };\n",
    "main.cjs": 'module.exports = require("./sibling.js").n + 1;\n',
  });
  try {
    let { proc, lines } = runCliFile(path.join(dir, "main.cjs"));
    assert.equal(proc.status, 0, proc.stderr);
    let result = lines.find((l) => l.type === "result");
    assert.equal(result.value, 42);
  } finally {
    cleanup(dir);
  }
});

test("CLI: --cjs routes a CommonJS .js file; without it the same file fails as before", () => {
  let dir = fixtureDir({
    "main.js": 'const os = require("node:os");\nmodule.exports = os.platform();\n',
  });
  try {
    let file = path.join(dir, "main.js");
    let withFlag = runCliFile(file, ["--cjs"]);
    assert.equal(withFlag.proc.status, 0, withFlag.proc.stderr);
    assert.equal(withFlag.lines.find((l) => l.type === "result").value, os.platform());
    let without = runCliFile(file);
    assert.equal(without.proc.status, 1);
    let error = without.lines.find((l) => l.type === "error");
    assert.match(error.message, /require is not defined/);
  } finally {
    cleanup(dir);
  }
});

test("CLI: --scan --cjs prints one scan line for a CommonJS file", () => {
  let dir = fixtureDir({
    "main.js": [
      'const path = require("node:path");',
      'module.exports = path.join("a", "b");',
    ].join("\n"),
  });
  try {
    let { proc, lines } = runCliFile(path.join(dir, "main.js"), ["--scan", "--cjs"]);
    assert.equal(proc.status, 0, proc.stderr);
    let scans = lines.filter((l) => l.type === "scan");
    assert.equal(scans.length, 1);
    assert.ok(scans[0].summary.events > 0);
    assert.ok(Array.isArray(scans[0].findings));
  } finally {
    cleanup(dir);
  }
});

test("CLI: --cjs with --module is a usage error (exit 2)", () => {
  let dir = fixtureDir({ "main.js": "module.exports = 1;\n" });
  try {
    let proc = spawnSync(process.execPath, [CLI, path.join(dir, "main.js"), "--cjs", "--module"], {
      encoding: "utf8",
    });
    assert.equal(proc.status, 2);
    assert.match(proc.stderr, /--cjs cannot be combined with --module/);
  } finally {
    cleanup(dir);
  }
});
