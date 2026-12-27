// Tests for the 1.1.1 scan diff (src/scan-diff.js, CLI scan-diff):
// comparing two scan documents (src/scan.js) into resolved /
// introduced / persistent findings with score and summary deltas
// and one computed verdict — the validate step of the scan -> fix
// -> re-scan workflow. Deterministic, identity-matched, and honest
// about truncated scans.
"use strict";

const { test } = require("node:test");
const assert = require("node:assert/strict");
const { spawnSync } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const Iroh = require("../dist/iroh-node.js");

const CLI = path.join(__dirname, "..", "cli", "iroh.js");

const HOT = "let s = 0; for (let i = 0; i < 150; i++) { s += i; } s;";
const HOTTER = "let s = 0; for (let i = 0; i < 120; i++) { s += i; } s;";
const COOL = "let s = 0; for (let i = 0; i < 3; i++) { s += i; } s;";

function codes(list) {
  return list.map((entry) => entry.code);
}

test("diffScans of a scan with itself is unchanged", () => {
  let doc = Iroh.scanTrace(HOT);
  let diff = Iroh.diffScans(doc, doc);
  assert.equal(diff.verdict, "unchanged");
  assert.equal(diff.counts.resolved, 0);
  assert.equal(diff.counts.introduced, 0);
  assert.equal(diff.counts.persistent, doc.findings.length);
  assert.equal(diff.counts.changed, 0);
  assert.equal(diff.complete, true);
  assert.equal(diff.scores.coverage.delta, 0);
  assert.equal(diff.summary.findings.delta, 0);
});

test("a fixed hot loop resolves and the verdict is improved", () => {
  let before = Iroh.scanTrace(HOT);
  let after = Iroh.scanTrace(COOL);
  let diff = Iroh.diffScans(before, after);
  assert.ok(codes(diff.resolved).includes("HOT_LOOP"));
  assert.ok(!codes(diff.introduced).includes("HOT_LOOP"));
  assert.equal(diff.verdict, "improved");
  assert.equal(diff.summary.warnings.delta, -1);
});

test("a new hot loop is introduced and the verdict is regressed", () => {
  let diff = Iroh.diffScans(Iroh.scanTrace(COOL), Iroh.scanTrace(HOT));
  assert.ok(codes(diff.introduced).includes("HOT_LOOP"));
  assert.equal(diff.counts.resolved, 0);
  assert.equal(diff.verdict, "regressed");
});

test("a persistent finding reports its evidence movement", () => {
  let diff = Iroh.diffScans(Iroh.scanTrace(HOT), Iroh.scanTrace(HOTTER));
  let entry = diff.persistent.find((p) => p.code === "HOT_LOOP");
  assert.ok(entry, "HOT_LOOP persists across both scans");
  assert.equal(entry.changed, true);
  assert.equal(entry.evidenceDelta.iterations.before, 150);
  assert.equal(entry.evidenceDelta.iterations.after, 120);
  assert.equal(entry.evidenceDelta.iterations.delta, -30);
  // Movement without resolution/introduction and an even verdict
  // score is a wash the word "mixed" names, not an improvement.
  assert.equal(diff.verdict, "mixed");
});

test("verdict weights warnings double (fixed rule, computed)", () => {
  function docWith(findings) {
    return { findings: findings, scores: {}, summary: {} };
  }
  function finding(code, severity, hash) {
    return { code: code, severity: severity, message: "",
      evidence: { hash: hash }, neuron: null };
  }
  // Resolve an info, introduce a warning: 2*(0-1) + (1-0) = -1.
  let a = docWith([finding("ONE_SIDED_BRANCH", "info", 7)]);
  let b = docWith([finding("HOT_LOOP", "warning", 9)]);
  assert.equal(Iroh.diffScans(a, b).verdict, "regressed");
  // Resolve a warning, introduce an info: 2*(1-0) + (0-1) = +1.
  assert.equal(Iroh.diffScans(b, a).verdict, "improved");
  // Resolve an info, introduce a different info: 0, with movement.
  let c = docWith([finding("ZERO_ITERATION_LOOP", "info", 11)]);
  assert.equal(Iroh.diffScans(a, c).verdict, "mixed");
});

test("findingKey discriminates on hash, name, then sequence", () => {
  assert.equal(
    Iroh.findingKey({ code: "HOT_LOOP", evidence: { hash: 42 } }),
    "HOT_LOOP|hash:42");
  assert.equal(
    Iroh.findingKey({ code: "DEEP_RECURSION", evidence: { name: "f" } }),
    "DEEP_RECURSION|name:f");
  assert.equal(
    Iroh.findingKey({ code: "REPEATED_SEQUENCE",
      evidence: { sequence: ["a", "b"] } }),
    "REPEATED_SEQUENCE|seq:a,b");
  assert.equal(
    Iroh.findingKey({ code: "THROWING_PATH", evidence: { catches: 2 } }),
    "THROWING_PATH");
});

test("a truncated scan diffs as incomplete, never as full proof", () => {
  let full = Iroh.scanTrace(HOT);
  let capped = Iroh.scanTrace(HOT, { maxFindings: 0 });
  assert.ok(capped.summary.findingsTruncated > 0);
  let diff = Iroh.diffScans(full, capped);
  assert.equal(diff.complete, false);
  assert.ok(typeof diff.note === "string" && diff.note.includes("truncated"));
});

test("diffScans refuses non-scan documents", () => {
  assert.throws(() => Iroh.diffScans(null, Iroh.scanTrace(COOL)), TypeError);
  assert.throws(() => Iroh.diffScans(Iroh.scanTrace(COOL), { nope: 1 }),
    TypeError);
  assert.throws(() => Iroh.diffScans({ findings: "x" }, { findings: [] }),
    TypeError);
});

test("diffScans is deterministic: same pair, same document", () => {
  let before = Iroh.scanTrace(HOT);
  let after = Iroh.scanTrace(COOL);
  assert.equal(
    JSON.stringify(Iroh.diffScans(before, after)),
    JSON.stringify(Iroh.diffScans(before, after)));
});

// --- CLI: iroh scan-diff <before> <after> --------------------------

function tmpFile(name, content) {
  let dir = fs.mkdtempSync(path.join(os.tmpdir(), "iroh-scan-diff-"));
  let file = path.join(dir, name);
  fs.writeFileSync(file, content);
  return file;
}

function runCli(args) {
  return spawnSync(process.execPath, [CLI].concat(args), {
    encoding: "utf8",
  });
}

test("CLI scan-diff compares two bare scan documents", () => {
  let before = tmpFile("before.json", JSON.stringify(Iroh.scanTrace(HOT)));
  let after = tmpFile("after.json", JSON.stringify(Iroh.scanTrace(COOL)));
  let proc = runCli(["scan-diff", before, after]);
  assert.equal(proc.status, 0, proc.stderr);
  let lines = proc.stdout.split("\n").filter(Boolean)
    .map((line) => JSON.parse(line));
  assert.equal(lines.length, 1);
  assert.equal(lines[0].type, "scan-diff");
  assert.equal(lines[0].verdict, "improved");
  assert.ok(codes(lines[0].resolved).includes("HOT_LOOP"));
});

test("CLI scan-diff reads --scan JSONL output and exits 1 on regressed", () => {
  let coolProg = tmpFile("cool.js", COOL);
  let hotProg = tmpFile("hot.js", HOT);
  let coolOut = runCli([coolProg, "--scan"]);
  let hotOut = runCli([hotProg, "--scan"]);
  assert.equal(coolOut.status, 0, coolOut.stderr);
  assert.equal(hotOut.status, 0, hotOut.stderr);
  let before = tmpFile("before.jsonl", coolOut.stdout);
  let after = tmpFile("after.jsonl", hotOut.stdout);
  let proc = runCli(["scan-diff", before, after]);
  assert.equal(proc.status, 1, proc.stderr);
  let lines = proc.stdout.split("\n").filter(Boolean)
    .map((line) => JSON.parse(line));
  assert.equal(lines.length, 1);
  assert.equal(lines[0].verdict, "regressed");
  assert.ok(codes(lines[0].introduced).includes("HOT_LOOP"));
});

test("CLI scan-diff on a missing or scan-less file is a usage error", () => {
  let missing = path.join(os.tmpdir(), "iroh-scan-diff-nope.json");
  let proc = runCli(["scan-diff", missing, missing]);
  assert.equal(proc.status, 2);
  assert.ok(proc.stderr.includes("scan-diff"));
  let junk = tmpFile("junk.json", "{\"hello\":\"world\"}\n");
  let ok = tmpFile("ok.json", JSON.stringify(Iroh.scanTrace(COOL)));
  let proc2 = runCli(["scan-diff", junk, ok]);
  assert.equal(proc2.status, 2);
  assert.ok(proc2.stderr.includes("no scan document"));
});

// NVIDIA-upgrade programme (27 Dec 2026): scan-diff honesty regressions.
test("a scan that does not record truncation diffs as incomplete", () => {
  let doc = Iroh.scanTrace(HOT);
  let stripped = JSON.parse(JSON.stringify(doc));
  delete stripped.summary.findingsTruncated;
  let diff = Iroh.diffScans(stripped, doc);
  assert.equal(diff.complete, false);
});
test("a persistent warning whose evidence worsens is regressed", () => {
  let before = Iroh.scanTrace(HOT);
  let after = JSON.parse(JSON.stringify(before));
  for (const f of after.findings) {
    if (f.evidence && typeof f.evidence.iterations === "number") f.evidence.iterations *= 1000;
  }
  let diff = Iroh.diffScans(before, after);
  assert.equal(diff.verdict, "regressed");
});
