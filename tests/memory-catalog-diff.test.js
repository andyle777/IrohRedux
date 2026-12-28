"use strict";

// The catalog checker's stale verdicts must name the differing paths
// (missing / unexpected / mismatched), not just announce staleness.
// Added 29 Dec 2026 with the check_database() per-path diff.

const { test } = require("node:test");
const assert = require("node:assert/strict");
const { spawnSync } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");

const SCRIPT = path.join(__dirname, "..", "scripts", "build-memory-catalog.py");
const SOURCE_DB = path.join(__dirname, "..", "memory", "iroh-memory.sqlite3");
const PYTHON = process.env.IROH_PYTHON || "python3";
const ZERO_DIGEST = "0".repeat(64);
const F_DIGEST = "f".repeat(64);

function pythonAvailable(t) {
  const probe = spawnSync(PYTHON, ["--version"], { encoding: "utf8" });
  if (probe.error && probe.error.code === "ENOENT") {
    t.skip("python3 is not installed");
    return false;
  }
  return true;
}

function tamperedCopy(t, tamperSql) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "iroh-catalog-diff-"));
  const db = path.join(dir, "catalog.sqlite3");
  fs.copyFileSync(SOURCE_DB, db);
  const tamper = spawnSync(
    PYTHON,
    ["-c", "import sqlite3, sys; c = sqlite3.connect(sys.argv[1]); " + tamperSql + "; c.commit()", db],
    { encoding: "utf8" }
  );
  assert.equal(tamper.status, 0, tamper.stderr);
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  return db;
}

function runCheck(db) {
  return spawnSync(PYTHON, [SCRIPT, "--check", "--output", db], { encoding: "utf8" });
}

test("stale documents verdict names missing and unexpected paths", (t) => {
  if (!pythonAvailable(t)) return;
  const sql =
    "c.execute(\"DELETE FROM memory_documents WHERE path = (SELECT path FROM memory_documents LIMIT 1)\"); " +
    "c.execute(\"INSERT INTO memory_documents VALUES ('zzz-unexpected.md', 'text/plain', 'x', '" + ZERO_DIGEST + "')\")";
  const db = tamperedCopy(t, sql);
  const result = runCheck(db);
  assert.notEqual(result.status, 0);
  const output = (result.stderr || "") + (result.stdout || "");
  assert.match(output, /catalog documents are stale: missing=\['[^']+'\], unexpected=\['zzz-unexpected\.md'\], mismatched=\[\]/);
});

test("stale artifacts verdict names the mismatched path", (t) => {
  if (!pythonAvailable(t)) return;
  const sql =
    "c.execute(\"UPDATE json_artifacts SET sha256 = '" + F_DIGEST + "' WHERE path = (SELECT path FROM json_artifacts LIMIT 1)\")";
  const db = tamperedCopy(t, sql);
  const result = runCheck(db);
  assert.notEqual(result.status, 0);
  const output = (result.stderr || "") + (result.stdout || "");
  assert.match(output, /catalog JSON artifacts are stale: missing=\[\], unexpected=\[\], mismatched=\['[^']+'\]/);
});
