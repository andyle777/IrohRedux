import { TEMP_VAR_BASE } from "./cfg";
import { INSTR, CATEGORY } from "./labels";

import { generate as gen } from "astring";
import { parseWithDecorators as prs } from "./decorators-plugin";

// unique temporary variable index
let utvidx = 1;
export function reserveTempVarId() {
  return (
    `${TEMP_VAR_BASE}${utvidx++}`
  );
};

// general unique index
let uidx = 1;
export function uid() {
  return uidx++;
};

// unique branch index
let ubidx = 1;
export function uBranchHash() {
  return ubidx++;
};

// Reset the patch counters at the start of a patch run (Stage.patch).
// They are module-level counters, so without this the hashes, temp
// variable names and $$ANON_ names in one trace depend on how many
// traces this process has already run — the same program traced twice
// in one process got different event hashes, and analyze() embeds
// those hashes in its findings, so its output was not byte-stable
// across calls in one process. Patching is synchronous, so no two
// patch runs can interleave and collide; every counter is consumed
// only inside one patch run (hashes, temp vars, anonymous-function
// names, frame and patcher uids), so resetting per run is safe.
// The Stage key is deliberately NOT one of these counters: it
// identifies a live Stage in Iroh.stages (src/stage/index.js keeps
// its own never-reset sequence), so it must stay unique across runs.
export function resetPatchCounters() {
  utvidx = 1;
  uidx = 1;
  ubidx = 1;
};

export function parse(input, options) {
  // Same default as helpers.parse: Acorn 8 requires ecmaVersion.
  // "latest" + allowHashBang: see helpers.parse.
  return prs(input, Object.assign({ ecmaVersion: "latest", allowHashBang: true }, options));
};

export function generate() {
  return gen.apply(null, arguments);
};

// --- Event projection (shared by Iroh.trace() and the CLI) ---------------

// Event fields that are safe to copy onto a plain event object. Everything
// else on a RuntimeEvent (instance, node, location) is an internal
// reference and is never serialized.
const TRACE_EVENT_FIELDS = [
  "name", "value", "result", "return", "op", "test", "left", "right",
  "arguments", "object", "property", "context", "scope", "kind", "label",
  "prefix", "external", "sloppy", "isDefault", "default", "callee",
];

function instructionName(type) {
  for (let key in INSTR) {
    if (INSTR[key] === type) return key;
  }
  return String(type);
}

function categoryName(category) {
  for (let key in CATEGORY) {
    if (CATEGORY[key] === category) return key;
  }
  return String(category);
}

export function safeValue(value, depth, seen, owner) {
  if (value === null) return null;
  // A traced program's `Iroh` is the engine instance itself: serializing
  // the live singleton embeds its mutable state (the stages map, the
  // assertion record), so two traces of one program are never
  // byte-identical. Emit a stable token instead. `owner` is the instance
  // eventToJSON was called on; callers that pass none keep the old shape.
  if (owner !== void 0 && value === owner) return "[Iroh]";
  switch (typeof value) {
    case "undefined": return null;
    case "function": return "[Function " + (value.name || "anonymous") + "]";
    case "bigint": return value.toString() + "n";
    case "symbol": return value.toString();
    case "string":
    case "number":
    case "boolean":
      return value;
  }
  // `instanceof` walks the prototype chain, so a Proxy with a
  // throwing getPrototypeOf trap — or a throwing `message` getter
  // on an Error — would abort the trace the same way the throwing
  // `then` getter did. Guard the whole branch and fall back like
  // any other unserializable value.
  try {
    if (value instanceof Error) return { error: value.message };
  } catch (e) {
    return "[Unserializable]";
  }
  // A throwing getter (e.g. `get then() { throw ... }`) must not abort
  // the trace: the traced program merely passes the object along and
  // never reads `.then`. Read it guarded and fall back like any other
  // unserializable value.
  let then;
  try {
    then = value.then;
  } catch (e) {
    return "[Unserializable]";
  }
  if (typeof then === "function") return "[Promise]";
  if (depth <= 0) return "[Object]";
  if (seen.has(value)) return "[Circular]";
  seen.add(value);
  if (Array.isArray(value)) {
    // Element access on a Proxy array can throw the same way: guard
    // the whole walk, not just each element.
    try {
      return value.map((v) => safeValue(v, depth - 1, seen, owner));
    } catch (e) {
      return "[Unserializable]";
    }
  }
  let out = {};
  // Indexed loop, not for...of: the browser bundle is transpiled by
  // buble, which cannot compile for...of.
  // Object.keys sits outside the per-key try below, so a Proxy whose
  // ownKeys trap throws (or a throwing [[OwnPropertyKeys]]) would
  // abort the trace even though the program never enumerates the
  // object. Guard it the same way.
  let keys;
  try {
    keys = Object.keys(value);
  } catch (e) {
    return "[Unserializable]";
  }
  for (let ii = 0; ii < keys.length; ++ii) {
    let key = keys[ii];
    try {
      out[key] = safeValue(value[key], depth - 1, seen, owner);
    } catch (e) {
      out[key] = "[Unserializable]";
    }
  }
  return out;
};

// Point the caller's stdout routes at stderr for the duration of
// a traced run, and hand back a function that restores them — or
// null when there is nothing to protect. The CLI has wrapped its
// own in-process run paths this way since round 3
// (withProgramOutputOnStderr in cli/iroh.js) so its stdout stays a
// pure JSONL stream; the library entry points had no equivalent, so
// a library caller's stdout took the traced program's prints raw
// (round-3.1 follow-up). The swap: every stdout-writing console
// method is replaced by the same method of one Console instance
// bound to stderr (one shared instance — the stateful partners
// time/timeEnd, count/countReset, group/groupEnd must share state),
// and process.stdout.write is pointed at stderr too, since a
// program writing to stdout directly bypasses console entirely.
// fs.writeSync(1, …) / fs.write(1, …) bypass BOTH of those swaps —
// they write to the raw descriptor, never touching
// process.stdout.write — so, where the fs module can be reached,
// an fd-1 first argument is rewritten to fd 2 for the run as well.
// The CLI's guard (withProgramOutputOnStderr in cli/iroh.js) has
// done this since the round-3.1 follow-up; the library guard
// shipped without it, so the fd-1 bypass stayed open for library
// callers (Live Test #1 defect D1). fs is reached through the
// CJS bundle's `require`, the getChildProcessSync pattern in
// irohscript-bridge.js: in the ESM and browser bundles `require`
// is undefined, so the fs redirect is skipped there (the console
// and stdout.write swaps still apply) — a static node:fs import
// would break the browser build. Outside Node (the browser
// bundle) there is no process stdout to protect, so the run goes
// ahead unwrapped (null restore). A nested swap captures the
// outer swap's state as its originals, so restoring the inner one
// hands control back to the outer, which restores the true
// originals when it finishes.
function swapProgramOutputToStderr() {
  if (
    typeof process === "undefined" || !process.stdout ||
    typeof process.stdout.write !== "function" ||
    !process.stderr || typeof process.stderr.write !== "function" ||
    typeof console === "undefined" || typeof console.Console !== "function"
  ) {
    return null;
  }
  let stderrConsole = null;
  try {
    stderrConsole = new console.Console({ stdout: process.stderr, stderr: process.stderr });
  } catch (e) {
    return null;
  }
  let methods = ["log", "info", "debug", "dir", "dirxml", "table", "time", "timeEnd", "timeLog", "count", "countReset", "group", "groupCollapsed", "groupEnd", "clear"];
  let originals = {};
  for (let ii = 0; ii < methods.length; ++ii) {
    let m = methods[ii];
    if (typeof console[m] === "function" && typeof stderrConsole[m] === "function") {
      originals[m] = console[m];
      console[m] = stderrConsole[m].bind(stderrConsole);
    }
  }
  let origWrite = process.stdout.write;
  process.stdout.write = function(chunk, encoding, callback) {
    if (typeof encoding === "function") {
      callback = encoding;
      encoding = undefined;
    }
    return process.stderr.write(chunk, encoding, callback);
  };
  // The fd-1 redirect (see the header comment): rewrite an fd-1
  // first argument to fd 2 in fs.writeSync / fs.write for the run;
  // any other fd passes through untouched. Written with an
  // arguments loop, not rest/spread — the browser bundle is
  // transpiled by buble and src/ stays ES2015-conservative.
  let fsModule = null;
  if (typeof require === "function") {
    try {
      fsModule = require("node:fs");
    } catch (e) {
      fsModule = null;
    }
  }
  let origFsWriteSync = null;
  let origFsWrite = null;
  if (
    fsModule &&
    typeof fsModule.writeSync === "function" &&
    typeof fsModule.write === "function"
  ) {
    origFsWriteSync = fsModule.writeSync;
    origFsWrite = fsModule.write;
    fsModule.writeSync = function(fd) {
      let args = [fd === 1 ? 2 : fd];
      for (let ai = 1; ai < arguments.length; ++ai) args.push(arguments[ai]);
      return origFsWriteSync.apply(this, args);
    };
    fsModule.write = function(fd) {
      let args = [fd === 1 ? 2 : fd];
      for (let ai = 1; ai < arguments.length; ++ai) args.push(arguments[ai]);
      return origFsWrite.apply(this, args);
    };
  }
  return function restore() {
    for (let ii = 0; ii < methods.length; ++ii) {
      let m = methods[ii];
      if (originals[m]) console[m] = originals[m];
    }
    process.stdout.write = origWrite;
    if (origFsWriteSync) fsModule.writeSync = origFsWriteSync;
    if (origFsWrite) fsModule.write = origFsWrite;
  };
}

// Run a synchronous traced program with its stdout pointed at
// stderr, restoring everything when it returns or throws. The sync
// counterpart of withProgramOutputOnStderrAsync below; used by the
// sync library entry points (analyzeTrace, scanTrace, trace).
export function withProgramOutputOnStderr(fn) {
  let restore = swapProgramOutputToStderr();
  if (!restore) return fn();
  try {
    return fn();
  } finally {
    restore();
  }
}

// Run an async traced program with its stdout pointed at stderr,
// and restore everything when it settles — on success and on
// rejection alike. Used by the async library entry points
// (analyzeTraceAsync, scanTraceAsync, traceAsync).
export function withProgramOutputOnStderrAsync(fn) {
  let restore = swapProgramOutputToStderr();
  if (!restore) return fn();
  let out;
  try {
    out = fn();
  } catch (e) {
    restore();
    throw e;
  }
  return Promise.resolve(out).then(
    function(value) { restore(); return value; },
    function(err) { restore(); throw err; }
  );
}

// Turn one RuntimeEvent into a plain, JSON-safe object:
// { type: "event", event: "FUNCTION_CALL", category: "CALL",
//   trigger: "before", hash, indent, ...event fields }.
// The CLI (cli/iroh.js) uses this too, so its JSON lines and
// Iroh.trace() events are the same shape.
export function eventToJSON(event, trigger) {
  let line = {
    type: "event",
    event: instructionName(event.type),
    category: categoryName(event.category),
    trigger: trigger,
    hash: event.hash,
    indent: event.indent,
  };
  // Indexed loop, not for...of: the browser bundle is transpiled by
  // buble, which cannot compile for...of.
  for (let ii = 0; ii < TRACE_EVENT_FIELDS.length; ++ii) {
    let field = TRACE_EVENT_FIELDS[ii];
    if (event[field] !== void 0 && event[field] !== null) {
      // `this` is the Iroh instance eventToJSON was called on (it is a
      // prototype method): pass it as the owner so the instance itself
      // serializes as "[Iroh]" instead of its mutable state. Called
      // unbound, `this` is undefined and the shape is unchanged.
      line[field] = safeValue(event[field], 3, new Set(), this);
    }
  }
  return line;
};
