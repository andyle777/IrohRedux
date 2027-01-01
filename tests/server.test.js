// Server / node tests — the phone is the local server, the laptop
// is a local node (see SERVER.md). A server and a node run on this
// box as two local processes (in-process server + a CLI child for
// the node); there is no real phone or second machine here, so the
// phone-server + laptop-node split is proven with a server started
// with --local-legs javascript (the phone simulation: only the JS
// leg runs locally) and a node child that supplies the rest.
// Every test binds loopback only (127.0.0.1, ephemeral ports), so
// the suite needs no internet and no second interface.
"use strict";

const { test } = require("node:test");
const assert = require("node:assert/strict");
const { spawn, spawnSync } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const http = require("node:http");

const Iroh = require("../dist/iroh-node.js");
const { startServer } = require("../lib/serve");

const CLI = path.join(__dirname, "..", "cli", "iroh.js");
const LOOP_JS = "let t = 0;\nfor (let i = 0; i < 150; i++) {\n  t += i;\n}\nt;\n";
const PY_CODE = "x = 1\nprint(x + 1)\n";

// Row 10 (27 Dec 2026): serve requires a token of at least
// 32 characters on every bind, loopback included, so every
// test server below starts with one and the requests that
// need auth carry it. /health and /capabilities stay open
// and are still exercised without the header.
const TEST_TOKEN = "t".repeat(32);

function request(port, method, pathname, body, token) {
  return new Promise((resolve, reject) => {
    let payload = body === undefined ? null : JSON.stringify(body);
    let headers = { "Content-Type": "application/json" };
    if (payload !== null) headers["Content-Length"] = Buffer.byteLength(payload);
    if (token) headers["x-iroh-token"] = token;
    let req = http.request(
      { host: "127.0.0.1", port: port, path: pathname, method: method, headers: headers },
      (res) => {
        let chunks = [];
        res.on("data", (c) => chunks.push(c));
        res.on("end", () => {
          let text = Buffer.concat(chunks).toString("utf8");
          let parsed = null;
          try {
            parsed = text ? JSON.parse(text) : {};
          } catch (e) {
            reject(new Error("server returned non-JSON: " + text.slice(0, 200)));
            return;
          }
          resolve({ status: res.statusCode, body: parsed });
        });
      }
    );
    req.on("error", reject);
    if (payload !== null) req.write(payload);
    req.end();
  });
}

// Raw request with caller-controlled headers — the request()
// helper above always sends Content-Type: application/json and
// never an Origin, which is exactly the shape the drive-by guard
// must NOT be tested with. This one sends only what it is told.
function rawRequest(port, method, pathname, opts) {
  opts = opts || {};
  return new Promise((resolve, reject) => {
    let payload = opts.body === undefined ? null : opts.body;
    let headers = {};
    if (opts.contentType) headers["Content-Type"] = opts.contentType;
    if (opts.origin) headers["Origin"] = opts.origin;
    if (opts.token) headers["x-iroh-token"] = opts.token;
    if (payload !== null) headers["Content-Length"] = Buffer.byteLength(payload);
    let req = http.request(
      { host: "127.0.0.1", port: port, path: pathname, method: method, headers: headers },
      (res) => {
        let chunks = [];
        res.on("data", (c) => chunks.push(c));
        res.on("end", () => {
          let text = Buffer.concat(chunks).toString("utf8");
          let parsed = null;
          try { parsed = text ? JSON.parse(text) : {}; } catch (e) { parsed = null; }
          resolve({ status: res.statusCode, body: parsed, text: text });
        });
      }
    );
    req.on("error", reject);
    if (payload !== null) req.write(payload);
    req.end();
  });
}

async function waitFor(predicate, timeoutMs, what) {
  let deadline = Date.now() + (timeoutMs || 10000);
  for (;;) {
    if (await predicate()) return;
    if (Date.now() > deadline) throw new Error("timed out waiting for: " + what);
    await new Promise((r) => setTimeout(r, 100));
  }
}

// The engine, run in-process: the reference a server trace must
// match exactly.
async function localJsTrace(code) {
  let events = [];
  let out = await Iroh.traceAsync(code, {
    events: "ALL",
    onEvent: (line) => { events.push(line); },
  });
  return { events: events, result: Iroh.safeValue(out.result, 4, new Set()) };
}

// The CLI, run directly: the reference a delegated leg must match.
function localCliTrace(code, language) {
  let dir = fs.mkdtempSync(path.join(os.tmpdir(), "iroh-server-test-"));
  try {
    let ext = language === "python" ? ".py" : language === "cpp" ? ".cpp" : ".js";
    let file = path.join(dir, "program" + ext);
    fs.writeFileSync(file, code, "utf8");
    let proc = spawnSync(process.execPath, [CLI, file, "--lang", language], { encoding: "utf8" });
    assert.equal(proc.status, 0, "local CLI run failed: " + proc.stderr);
    let events = [];
    let result = null;
    for (let line of proc.stdout.split("\n")) {
      line = line.trim();
      if (!line) continue;
      let obj = JSON.parse(line);
      if (obj.type === "event") events.push(obj);
      else if (obj.type === "result") result = obj.value;
    }
    return { events: events, result: result };
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
}

test("server: a JS trace through the server matches the local engine exactly", async (t) => {
  let handle = await startServer({ host: "127.0.0.1", port: 0, longPollMs: 1000, quiet: true, token: TEST_TOKEN });
  t.after(() => handle.close());
  let health = await request(handle.port, "GET", "/health");
  assert.equal(health.status, 200);
  assert.equal(health.body.service, "iroh");
  assert.equal(health.body.version, "1.2.0");
  assert.ok(health.body.distSha);
  assert.ok(handle.addresses.indexOf("127.0.0.1") !== -1);
  let res = await request(handle.port, "POST", "/trace", { language: "javascript", code: LOOP_JS }, TEST_TOKEN);
  assert.equal(res.status, 200, JSON.stringify(res.body).slice(0, 300));
  assert.equal(res.body.ranOn, "local");
  assert.equal(res.body.language, "javascript");
  let local = await localJsTrace(LOOP_JS);
  assert.deepEqual(
    res.body.events.map(({ language, ...event }) => event),
    local.events.map(({ language, ...event }) => event)
  );
  assert.deepEqual(res.body.result, local.result);
  assert.equal(res.body.result, 11175);
});

test("server: /scan and /analyze through the server carry the HOT_LOOP finding", async (t) => {
  let handle = await startServer({ host: "127.0.0.1", port: 0, longPollMs: 1000, quiet: true, token: TEST_TOKEN });
  t.after(() => handle.close());
  let scan = await request(handle.port, "POST", "/scan", { language: "javascript", code: LOOP_JS }, TEST_TOKEN);
  assert.equal(scan.status, 200);
  assert.equal(scan.body.ranOn, "local");
  assert.equal(scan.body.findings[0].code, "HOT_LOOP");
  assert.equal(scan.body.summary.events, 763);
  let analysis = await request(handle.port, "POST", "/analyze", { language: "javascript", code: LOOP_JS }, TEST_TOKEN);
  assert.equal(analysis.status, 200);
  assert.equal(analysis.body.ranOn, "local");
  assert.ok(analysis.body.findings.some((f) => f.code === "HOT_LOOP"));
});

test("server: /translate through the server returns the code and the report", async (t) => {
  let handle = await startServer({ host: "127.0.0.1", port: 0, longPollMs: 1000, quiet: true, token: TEST_TOKEN });
  t.after(() => handle.close());
  let res = await request(handle.port, "POST", "/translate", {
    from: "javascript",
    to: "python",
    code: "function add(a, b) { return a + b; }\nconsole.log(add(2, 3));\n",
  }, TEST_TOKEN);
  assert.equal(res.status, 200);
  assert.equal(res.body.ranOn, "local");
  assert.equal(res.body.report.ok, true);
  assert.match(res.body.code, /def add/);
});

test("server: /capabilities matches the CLI report and lists registered nodes", async (t) => {
  let handle = await startServer({ host: "127.0.0.1", port: 0, longPollMs: 1000, quiet: true, token: TEST_TOKEN });
  t.after(() => handle.close());
  let res = await request(handle.port, "GET", "/capabilities");
  assert.equal(res.status, 200);
  assert.equal(res.body.node, process.version);
  assert.ok(Array.isArray(res.body.legs));
  assert.ok(res.body.legs.some((l) => l.leg === "javascript" && l.available));
  assert.deepEqual(res.body.nodes, []);
});

test("server: a leg no node can run returns an honest 503, never a faked result", async (t) => {
  // Phone simulation: only javascript runs locally, no node connected.
  let handle = await startServer({ host: "127.0.0.1", port: 0, longPollMs: 1000, quiet: true, localLegs: ["javascript"], token: TEST_TOKEN });
  t.after(() => handle.close());
  let res = await request(handle.port, "POST", "/trace", { language: "python", code: PY_CODE }, TEST_TOKEN);
  assert.equal(res.status, 503);
  assert.equal(res.body.leg, "python");
  assert.match(res.body.reason, /no connected node can run python/);
  assert.equal(res.body.events, undefined);
  // JavaScript still runs locally on the same server.
  let js = await request(handle.port, "POST", "/trace", { language: "javascript", code: "1 + 1;" }, TEST_TOKEN);
  assert.equal(js.status, 200);
  assert.equal(js.body.ranOn, "local");
  assert.equal(js.body.result, 2);
});

test("server+node: a Python leg delegated to a node matches a local run", async (t) => {
  let handle = await startServer({ host: "127.0.0.1", port: 0, longPollMs: 1000, quiet: true, localLegs: ["javascript"], token: TEST_TOKEN });
  let nodeProc = spawn(process.execPath, [CLI, "node", "--server", "127.0.0.1:" + handle.port, "--token", TEST_TOKEN], {
    stdio: ["ignore", "pipe", "pipe"],
  });
  // Teardown order matters (t.after runs in registration order):
  // kill the node first, then close the server. Closing first
  // used to hang: server.close() waits for the node's keep-alive
  // long-poll socket, and the node re-polls on it at once.
  t.after(() => {
    try {
      nodeProc.kill("SIGTERM");
    } catch (e) {
      // Already gone.
    }
  });
  t.after(() => handle.close());
  // Wait until the server sees the node (registration is the proof
  // the long-poll loop is alive).
  await waitFor(async () => {
    let health = await request(handle.port, "GET", "/health");
    return health.body.nodes === 1;
  }, 15000, "node registration");
  let res = await request(handle.port, "POST", "/trace", { language: "python", code: PY_CODE }, TEST_TOKEN);
  assert.equal(res.status, 200, JSON.stringify(res.body).slice(0, 300));
  assert.notEqual(res.body.ranOn, "local");
  assert.match(res.body.ranOn, /-/); // hostname-pid
  let local = localCliTrace(PY_CODE, "python");
  // The Python tracer's event hash is a CRC32 of kind:file:site,
  // and the two runs write the same code to different temp files,
  // so the hash legitimately differs — compare everything else.
  function stripHashes(events) {
    return events.map((e) => {
      let copy = Object.assign({}, e);
      delete copy.hash;
      return copy;
    });
  }
  assert.deepEqual(stripHashes(res.body.events), stripHashes(local.events));
  assert.deepEqual(res.body.result, local.result);
});

test("server: close() resolves while a node is still long-polling", async (t) => {
  // Regression: close() used to hang forever when a node was
  // mid-poll, because server.close() waits for the keep-alive
  // poll socket and the node re-polls on it at once. The node is
  // deliberately left alive here — close() must resolve anyway.
  let handle = await startServer({ host: "127.0.0.1", port: 0, longPollMs: 1000, quiet: true, localLegs: ["javascript"], token: TEST_TOKEN });
  let nodeProc = spawn(process.execPath, [CLI, "node", "--server", "127.0.0.1:" + handle.port, "--token", TEST_TOKEN], {
    stdio: ["ignore", "pipe", "pipe"],
  });
  t.after(() => {
    try { nodeProc.kill("SIGTERM"); } catch (e) { /* already gone */ }
  });
  await waitFor(async () => {
    let health = await request(handle.port, "GET", "/health");
    return health.body.nodes === 1;
  }, 15000, "node registration");
  // The node's first poll starts right after registration and is
  // held for longPollMs (1000 ms), so 100 ms in it is definitely
  // in flight — the state close() used to deadlock on.
  await new Promise((r) => setTimeout(r, 100));
  // Assert the race outcome, not the later state: a close() that
  // only resolves once the node is killed must still fail here.
  // The timeout is unref'd: a ref'd 10 s timer would hold the
  // test file's process open for the full 10 s even after the
  // test passes (the listening server keeps the loop alive until
  // the race settles, so the timer still fires on old code).
  let timer;
  let outcome = await Promise.race([
    handle.close().then(() => "closed"),
    new Promise((r) => { timer = setTimeout(() => r("timeout"), 10000); if (timer.unref) timer.unref(); }),
  ]);
  if (outcome === "timeout") {
    // Old code: close() never resolves while the node polls. Kill
    // the node so the server can still shut down cleanly, then
    // report the failure instead of hanging the file.
    nodeProc.kill("SIGTERM");
    await handle.close();
  }
  assert.equal(outcome, "closed", "handle.close() did not resolve while a node was polling");
});

test("server: --token requires x-iroh-token on executing routes, /health stays open", async (t) => {
  let handle = await startServer({ host: "127.0.0.1", port: 0, longPollMs: 1000, quiet: true, token: "s".repeat(32) });
  t.after(() => handle.close());
  let noToken = await request(handle.port, "POST", "/trace", { language: "javascript", code: "1;" });
  assert.equal(noToken.status, 401);
  let wrongToken = await request(handle.port, "POST", "/trace", { language: "javascript", code: "1;" }, "nope");
  assert.equal(wrongToken.status, 401);
  // Self-scan round 3, gap 10a: checkToken now uses
  // crypto.timingSafeEqual with a length guard. A same-length
  // wrong token exercises the constant-time path (a different-
  // length token only exercises the guard); it must still 401.
  let sameLengthWrongToken = await request(handle.port, "POST", "/trace", { language: "javascript", code: "1;" }, "s".repeat(31) + "x");
  assert.equal(sameLengthWrongToken.status, 401);
  let withToken = await request(handle.port, "POST", "/trace", { language: "javascript", code: "1;" }, "s".repeat(32));
  assert.equal(withToken.status, 200);
  assert.equal(withToken.body.result, 1);
  let health = await request(handle.port, "GET", "/health");
  assert.equal(health.status, 200);
});

// Scan rows 3 + 10 (22 Dec 2026): the browser drive-by guard.
// A web page in a local browser fires cross-origin requests with
// an Origin header and — for a "simple request" — a non-JSON
// content type whose body the old readBody parsed as JSON anyway.
// Both shapes must now be refused BEFORE execution, while the
// legitimate clients keep working: curl / the node client send
// no Origin and Content-Type: application/json.
test("server: drive-by guard refuses cross-origin and non-JSON posts, legitimate clients unaffected", async (t) => {
  let handle = await startServer({ host: "127.0.0.1", port: 0, longPollMs: 1000, quiet: true, token: TEST_TOKEN });
  t.after(() => handle.close());
  let body = JSON.stringify({ language: "javascript", code: "1 + 1;" });
  // Cross-origin Origin, JSON content type: refused 403.
  let crossJson = await rawRequest(handle.port, "POST", "/trace", { origin: "http://evil.example.com", contentType: "application/json", body: body });
  assert.equal(crossJson.status, 403, JSON.stringify(crossJson.body).slice(0, 200));
  assert.match(crossJson.body.error.message, /cross-origin/);
  // The drive-by shape itself: cross-origin Origin + text/plain
  // simple request. Refused (Origin check fires first: 403).
  let driveBy = await rawRequest(handle.port, "POST", "/trace", { origin: "http://evil.example.com", contentType: "text/plain", body: body });
  assert.equal(driveBy.status, 403);
  // A sandboxed page sends Origin: null — also refused.
  let nullOrigin = await rawRequest(handle.port, "POST", "/trace", { origin: "null", contentType: "text/plain", body: body });
  assert.equal(nullOrigin.status, 403);
  // Non-JSON content type with no Origin: refused 415 before the
  // body is read as JSON.
  let wrongType = await rawRequest(handle.port, "POST", "/trace", { contentType: "text/plain", body: body });
  assert.equal(wrongType.status, 415, JSON.stringify(wrongType.body).slice(0, 200));
  assert.match(wrongType.body.error.message, /Content-Type must be application\/json/);
  // A form-encoded post (the other simple-request shape): 415.
  let form = await rawRequest(handle.port, "POST", "/trace", { contentType: "application/x-www-form-urlencoded", body: "language=javascript&code=1" });
  assert.equal(form.status, 415);
  // Missing Content-Type entirely: 415.
  let noType = await rawRequest(handle.port, "POST", "/trace", { body: body });
  assert.equal(noType.status, 415);
  // The guard covers every state-changing route, not just /trace:
  // node registration with a cross-origin Origin is refused too.
  let crossNodes = await rawRequest(handle.port, "POST", "/nodes", { origin: "http://evil.example.com", contentType: "application/json", body: JSON.stringify({ id: "x", legs: [] }) });
  assert.equal(crossNodes.status, 403);
  // Legitimate non-browser client: no Origin + JSON succeeds.
  let legit = await rawRequest(handle.port, "POST", "/trace", { token: TEST_TOKEN, contentType: "application/json", body: body });
  assert.equal(legit.status, 200, JSON.stringify(legit.body).slice(0, 200));
  assert.equal(legit.body.result, 2);
  // JSON with a charset parameter is still JSON.
  let charset = await rawRequest(handle.port, "POST", "/trace", { token: TEST_TOKEN, contentType: "application/json; charset=utf-8", body: body });
  assert.equal(charset.status, 200);
  // Same-origin Origin (the server's own host:port): succeeds.
  let sameOrigin = await rawRequest(handle.port, "POST", "/trace", { token: TEST_TOKEN, origin: "http://127.0.0.1:" + handle.port, contentType: "application/json", body: body });
  assert.equal(sameOrigin.status, 200, JSON.stringify(sameOrigin.body).slice(0, 200));
  assert.equal(sameOrigin.body.result, 2);
  // Loopback spelling swap (localhost Origin, 127.0.0.1 Host,
  // same port): succeeds.
  let localhostOrigin = await rawRequest(handle.port, "POST", "/trace", { token: TEST_TOKEN, origin: "http://localhost:" + handle.port, contentType: "application/json", body: body });
  assert.equal(localhostOrigin.status, 200);
  // A loopback Origin on the WRONG port is not this server: 403.
  let wrongPort = await rawRequest(handle.port, "POST", "/trace", { origin: "http://127.0.0.1:9", contentType: "application/json", body: body });
  assert.equal(wrongPort.status, 403);
  // GET routes are not gated by the guard: /health stays open
  // even with a cross-origin Origin attached.
  let health = await rawRequest(handle.port, "GET", "/health", { origin: "http://evil.example.com" });
  assert.equal(health.status, 200);
});

test("server: drive-by guard composes with token mode — token behaviour unchanged", async (t) => {
  let token = "t".repeat(32);
  let handle = await startServer({ host: "127.0.0.1", port: 0, longPollMs: 1000, quiet: true, token: token });
  t.after(() => handle.close());
  let body = JSON.stringify({ language: "javascript", code: "1 + 1;" });
  // Valid token + no Origin + JSON: still 200 (the node client's
  // shape when a token is configured).
  let ok = await rawRequest(handle.port, "POST", "/trace", { token: token, contentType: "application/json", body: body });
  assert.equal(ok.status, 200);
  assert.equal(ok.body.result, 2);
  // Missing token: still 401, exactly as before the guard.
  let noTok = await rawRequest(handle.port, "POST", "/trace", { contentType: "application/json", body: body });
  assert.equal(noTok.status, 401);
  // Valid token does NOT rescue a cross-origin request: 403.
  let cross = await rawRequest(handle.port, "POST", "/trace", { token: token, origin: "http://evil.example.com", contentType: "application/json", body: body });
  assert.equal(cross.status, 403);
  // Valid token does NOT rescue a non-JSON content type: 415.
  let wrongType = await rawRequest(handle.port, "POST", "/trace", { token: token, contentType: "text/plain", body: body });
  assert.equal(wrongType.status, 415);
});

test("server: bad input is a 400, unknown routes are 404", async (t) => {
  let handle = await startServer({ host: "127.0.0.1", port: 0, longPollMs: 1000, quiet: true, token: TEST_TOKEN });
  t.after(() => handle.close());
  let badLang = await request(handle.port, "POST", "/trace", { language: "cobol", code: "1;" }, TEST_TOKEN);
  assert.equal(badLang.status, 400);
  let badTarget = await request(handle.port, "POST", "/translate", { from: "javascript", to: "cobol", code: "1;" }, TEST_TOKEN);
  assert.equal(badTarget.status, 400);
  let unknown = await request(handle.port, "GET", "/nope");
  assert.equal(unknown.status, 404);
});


test("security: unauthenticated non-loopback bind is refused", async () => {
  await assert.rejects(async () => startServer({host:"0.0.0.0",port:0,quiet:true}), /token/);
});

// Row 10 (27 Dec 2026): the refusal above used to be the whole
// rule — loopback started with no token at all and any local
// process could execute. The token is now mandatory on every
// bind: no token, a short token, and the default (loopback)
// bind are all refused at startup, and the CLI surfaces the
// same refusal as exit 1 instead of starting a server.
test("security: loopback serve without a token is refused (row 10)", async () => {
  await assert.rejects(async () => startServer({host:"127.0.0.1",port:0,quiet:true}), /token/);
  await assert.rejects(async () => startServer({port:0,quiet:true}), /token/);
  await assert.rejects(async () => startServer({host:"::1",port:0,quiet:true}), /token/);
  await assert.rejects(async () => startServer({host:"127.0.0.1",port:0,quiet:true,token:"short"}), /at least 32 characters/);
});
test("security: the CLI refuses to start serve without --token (row 10)", async () => {
  let proc = spawnSync(process.execPath, [CLI, "serve", "--port", "18471"], { encoding: "utf8", timeout: 15000 });
  assert.equal(proc.status, 1, (proc.stdout || "") + (proc.stderr || ""));
  assert.match(proc.stderr, /token of at least 32 characters/);
});
test("security: worker polling requires its issued session", async t => {
  const h = await startServer({port:0,quiet:true,token:TEST_TOKEN});
  t.after(() => h.close());
  assert.equal(h.host,"127.0.0.1");
  const r = await request(h.port,"POST","/nodes",{id:"test-worker",legs:[]},TEST_TOKEN);
  assert.equal(r.status,200);
  assert.equal(typeof r.body.session,"string");
  assert.equal((await request(h.port,"GET","/jobs?node=test-worker",undefined,TEST_TOKEN)).status,403);
  assert.equal((await request(h.port,"POST","/nodes",{id:"test-worker",legs:[]},TEST_TOKEN)).status,409);
});

// Self-scan round 3, bug 3: lib/leg.js wrote translate input to the
// CLI's stdin with no 'error' listener on child.stdin (only
// child.on("error"), which covers spawn failure, not the stdin
// stream). A CLI that exits immediately + input larger than the
// ~64 KiB pipe buffer raised an uncaught EPIPE in the HOST process
// — runLeg never resolved and, through the server, the whole server
// died. runLeg must resolve with a leg error instead. (On the old
// code this test does not fail politely: the uncaught EPIPE kills
// the test process itself — which is exactly the bug.)
test("server: runLeg translate against an immediately-exiting CLI resolves with an error, not an uncaught EPIPE", async () => {
  const { runLeg } = require("../lib/leg");
  let dir = fs.mkdtempSync(path.join(os.tmpdir(), "iroh-leg-epipe-"));
  let cli = path.join(dir, "exit-fast.cjs");
  fs.writeFileSync(cli, "process.exit(0);\n", "utf8");
  try {
    let out = await runLeg({
      operation: "translate",
      language: "javascript",
      code: "x".repeat(200 * 1024),
      from: "javascript",
      to: "python",
      cliPath: cli,
      timeoutMs: 10000,
    });
    assert.ok(out.error, "a leg whose CLI died before reading stdin must report an error");
    assert.match(out.error.message, /Could not write to the CLI|Could not run the CLI|exited with code/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

// Self-scan round 3.1, item 2: the dead-waiter requeue (fix B) only
// screened sockets that were already dead at check time. A socket
// that dies after the check but before the write lands was still
// lost — the job sat "waiting" until the job timer failed it with a
// 504. deliverJob now watches the write (end callback + response
// 'close') and requeues the job on a detected failure.
//
// The test is fault-injection, not network timing, on purpose: a
// real socket kill races the server's close handling, and on
// loopback the FIN is processed first every time (20/20 trials),
// so the old code passed vacuously. The patch below destroys the
// poll socket inside ServerResponse.prototype.end — after the
// destroyed-check has passed, before the job bytes are written —
// which is exactly the window the fix closes. It is one-shot, scoped
// to GET /jobs poll responses, and restored in the finally.
test("server: a job handed to a poll socket that dies before the write lands is requeued, not lost to a 504", async (t) => {
  const NODE_ID = "fake-node-31";
  let handle = await startServer({ host: "127.0.0.1", port: 0, longPollMs: 1000, quiet: true, localLegs: ["javascript"], timeoutMs: 2000, token: TEST_TOKEN });
  t.after(() => handle.close());
  let origEnd = http.ServerResponse.prototype.end;
  let sabotageArmed = false;
  http.ServerResponse.prototype.end = function (...args) {
    let req = this.req;
    if (sabotageArmed && req && req.method === "GET" && typeof req.url === "string" && req.url.indexOf("/jobs?node=") === 0) {
      sabotageArmed = false;
      try { if (this.socket) this.socket.destroy(); } catch (e) { /* already gone */ }
    }
    return origEnd.apply(this, args);
  };
  // A minimal fake node: registers, long-polls, re-polls at once on
  // any poll failure or empty hold, and answers each job with a
  // canned trace result. It runs the leg for real nowhere — the
  // point here is redelivery of the job, not leg execution.
  let stopped = false;
  let currentPoll = null;
  let session = null;
  function postResult(job) {
    return new Promise((resolve, reject) => {
      let payload = JSON.stringify({ lease: job.lease, result: { events: [], result: 2 } });
      let req = http.request(
        { host: "127.0.0.1", port: handle.port, path: "/jobs/" + job.id + "/result", method: "POST",
          headers: { "Content-Type": "application/json", "Content-Length": Buffer.byteLength(payload), "x-iroh-token": TEST_TOKEN, "x-iroh-session": session } },
        (res) => { res.on("data", () => {}); res.on("end", resolve); }
      );
      req.on("error", reject);
      req.write(payload);
      req.end();
    });
  }
  function pollOnce() {
    if (stopped) return;
    currentPoll = http.request(
      { host: "127.0.0.1", port: handle.port, path: "/jobs?node=" + encodeURIComponent(NODE_ID), method: "GET", headers: { "x-iroh-token": TEST_TOKEN, "x-iroh-session": session } },
      (res) => {
        let chunks = [];
        res.on("data", (c) => chunks.push(c));
        res.on("end", () => {
          currentPoll = null;
          if (stopped) return;
          let parsed = null;
          try { parsed = JSON.parse(Buffer.concat(chunks).toString("utf8")); } catch (e) { pollOnce(); return; }
          if (parsed && parsed.job) {
            postResult(parsed.job).then(() => pollOnce()).catch(() => pollOnce());
            return;
          }
          pollOnce();
        });
      }
    );
    currentPoll.on("error", () => { currentPoll = null; if (!stopped) pollOnce(); });
    currentPoll.end();
  }
  try {
    let reg = await request(handle.port, "POST", "/nodes", { id: NODE_ID, legs: [{ leg: "python", available: true }] }, TEST_TOKEN);
    assert.equal(reg.status, 200, JSON.stringify(reg.body).slice(0, 200));
    session = reg.body.session;
    pollOnce();
    // Let the poll reach the server and be held before the job
    // arrives, so the delivery goes through the held-waiter path.
    await new Promise((r) => setTimeout(r, 250));
    sabotageArmed = true;
    let trace = request(handle.port, "POST", "/trace", { language: "python", code: PY_CODE }, TEST_TOKEN);
    let outcome = await Promise.race([
      trace,
      new Promise((r) => setTimeout(() => r("timeout"), 15000)),
    ]);
    assert.notEqual(outcome, "timeout", "the trace never resolved — the job was lost to a dead waiter");
    // Old code: the job was handed to the sabotaged socket and sat
    // "waiting" until the 2000 ms job timer failed it: 504.
    // Fixed code: the failed write requeues the job, the node
    // re-polls, and the same job comes back: 200 with the node's
    // canned result.
    assert.equal(outcome.status, 200, JSON.stringify(outcome.body).slice(0, 300));
    assert.equal(outcome.body.ranOn, NODE_ID);
    assert.equal(outcome.body.result, 2);
  } finally {
    stopped = true;
    if (currentPoll) { try { currentPoll.destroy(); } catch (e) { /* already gone */ } }
    http.ServerResponse.prototype.end = origEnd;
  }
});

// Self-scan round 3.1 follow-up (item 7), closed in the Track A
// round: a delivery write the kernel accepted reported success even
// when the node never read the job — the job then sat "waiting"
// until the job timer failed it with a 504. deliverJob now records
// a completed write in `unacked`, and the /jobs handler re-offers
// a still-waiting unacked job when its node polls again (under the
// poll protocol a node re-polls only after posting a result or
// after a failed poll/result path, so a fresh poll means the
// delivery never took effect there). The fake node below models
// the loss at the application layer — it reads the job, drops it
// without posting a result, and polls again — which is
// deterministic, unlike a kernel-level kill. Fails on the old code
// (the second poll is held, the job timer fires: 504) and passes
// on the fixed one (the same job is delivered twice and the trace
// resolves 200).
test("server: a job whose delivery the node never acts on is re-offered when the node polls again", async (t) => {
  const NODE_ID = "fake-node-tracka7";
  let handle = await startServer({ host: "127.0.0.1", port: 0, longPollMs: 1000, quiet: true, localLegs: ["javascript"], timeoutMs: 3000, token: TEST_TOKEN });
  t.after(() => handle.close());
  let stopped = false;
  let currentPoll = null;
  let session = null;
  let deliveries = [];
  function postResult(job) {
    return new Promise((resolve, reject) => {
      let payload = JSON.stringify({ lease: job.lease, result: { events: [], result: 2 } });
      let req = http.request(
        { host: "127.0.0.1", port: handle.port, path: "/jobs/" + job.id + "/result", method: "POST",
          headers: { "Content-Type": "application/json", "Content-Length": Buffer.byteLength(payload), "x-iroh-token": TEST_TOKEN, "x-iroh-session": session } },
        (res) => { res.on("data", () => {}); res.on("end", resolve); }
      );
      req.on("error", reject);
      req.write(payload);
      req.end();
    });
  }
  function pollOnce() {
    if (stopped) return;
    currentPoll = http.request(
      { host: "127.0.0.1", port: handle.port, path: "/jobs?node=" + encodeURIComponent(NODE_ID), method: "GET", headers: { "x-iroh-token": TEST_TOKEN, "x-iroh-session": session } },
      (res) => {
        let chunks = [];
        res.on("data", (c) => chunks.push(c));
        res.on("end", () => {
          currentPoll = null;
          if (stopped) return;
          let parsed = null;
          try { parsed = JSON.parse(Buffer.concat(chunks).toString("utf8")); } catch (e) { pollOnce(); return; }
          if (parsed && parsed.job) {
            deliveries.push(parsed.job.id);
            // Drop the FIRST delivery without a result — the
            // kernel-accepted, never-acted-on case. Answer any
            // redelivery properly.
            if (deliveries.length === 1) { pollOnce(); return; }
            postResult(parsed.job).then(() => pollOnce()).catch(() => pollOnce());
            return;
          }
          pollOnce();
        });
      }
    );
    currentPoll.on("error", () => { currentPoll = null; if (!stopped) pollOnce(); });
    currentPoll.end();
  }
  try {
    let reg = await request(handle.port, "POST", "/nodes", { id: NODE_ID, legs: [{ leg: "python", available: true }] }, TEST_TOKEN);
    assert.equal(reg.status, 200, JSON.stringify(reg.body).slice(0, 200));
    session = reg.body.session;
    pollOnce();
    await new Promise((r) => setTimeout(r, 250));
    let trace = request(handle.port, "POST", "/trace", { language: "python", code: PY_CODE }, TEST_TOKEN);
    let outcome = await Promise.race([
      trace,
      new Promise((r) => setTimeout(() => r("timeout"), 15000)),
    ]);
    assert.notEqual(outcome, "timeout", "the trace never resolved — the unacted delivery was not recovered");
    assert.equal(outcome.status, 200, JSON.stringify(outcome.body).slice(0, 300));
    assert.equal(outcome.body.ranOn, NODE_ID);
    assert.equal(outcome.body.result, 2);
    assert.equal(deliveries.length, 2, "the same job must be delivered exactly twice: the lost delivery and the re-offer");
    assert.equal(deliveries[0], deliveries[1], "the re-offer must be the same job, not a new one");
  } finally {
    stopped = true;
    if (currentPoll) { try { currentPoll.destroy(); } catch (e) { /* already gone */ } }
  }
});

// Triage follow-up (2026-12-15): the re-offer above closed the
// lost-delivery case but left a duplicate-execution exposure — a
// node that RAN the job and lost only its result post polls again,
// was re-offered the job, and ran it a second time; safety rested
// on "the legs are pure" plus first-result-wins. lib/node.js now
// remembers the outcomes it has produced and re-posts the stored
// outcome on a re-offer instead of re-running. This test drives
// the REAL node (a driver child that requires lib/node.js) with
// one fault injected: the node's first POST /jobs/:id/result is
// replaced by a request that fails before anything is sent — the
// ran-but-lost-result case, deterministically. The job's Python
// code appends a line to a counter file on every execution, so
// the execution count is observable: the fixed node leaves
// exactly one line; the old one left two.
test("server+node: a job whose result post is lost is re-offered but NOT re-executed", async (t) => {
  let handle = await startServer({ host: "127.0.0.1", port: 0, longPollMs: 1000, quiet: true, localLegs: ["javascript"], timeoutMs: 30000, token: TEST_TOKEN });
  let dir = fs.mkdtempSync(path.join(os.tmpdir(), "iroh-node-reoffer-"));
  let counter = path.join(dir, "counter.txt");
  let driver = path.join(dir, "driver.js");
  fs.writeFileSync(driver, [
    "\"use strict\";",
    "const http = require(\"node:http\");",
    "const { EventEmitter } = require(\"node:events\");",
    "const realRequest = http.request;",
    "let sabotaged = false;",
    "http.request = function (options, cb) {",
    "  let p = options && options.path;",
    "  if (!sabotaged && options && options.method === \"POST\" && typeof p === \"string\" && /^\\/jobs\\/[^/]+\\/result$/.test(p)) {",
    "    sabotaged = true;",
    "    let fake = new EventEmitter();",
    "    fake.write = () => true;",
    "    fake.destroy = () => {};",
    "    fake.setTimeout = () => {};",
    "    fake.end = () => { process.nextTick(() => fake.emit(\"error\", new Error(\"injected: result post lost\"))); };",
    "    return fake;",
    "  }",
    "  return realRequest.apply(this, arguments);",
    "};",
    "const { runNode } = require(process.env.IROH_NODE_LIB);",
    "runNode({ server: \"127.0.0.1:\" + process.env.IROH_TEST_PORT, token: process.env.IROH_TEST_TOKEN });",
    "",
  ].join("\n"));
  let nodeProc = spawn(process.execPath, [driver], {
    stdio: ["ignore", "pipe", "pipe"],
    env: Object.assign({}, process.env, {
      IROH_TEST_PORT: String(handle.port),
      IROH_TEST_TOKEN: TEST_TOKEN,
      IROH_NODE_LIB: path.join(__dirname, "..", "lib", "node.js"),
      IROH_TEST_COUNTER: counter,
    }),
  });
  t.after(() => {
    try { nodeProc.kill("SIGTERM"); } catch (e) { /* already gone */ }
  });
  t.after(() => handle.close());
  t.after(() => { try { fs.rmSync(dir, { recursive: true, force: true }); } catch (e) { /* best effort */ } });
  await waitFor(async () => {
    let health = await request(handle.port, "GET", "/health");
    return health.body.nodes === 1;
  }, 15000, "node registration");
  let code =
    "import os\n" +
    "with open(os.environ[\"IROH_TEST_COUNTER\"], \"a\") as f:\n" +
    "    f.write(\"x\\n\")\n" +
    "print(42)\n";
  let outcome = await Promise.race([
    request(handle.port, "POST", "/trace", { language: "python", code: code }, TEST_TOKEN),
    new Promise((r) => setTimeout(() => r("timeout"), 45000)),
  ]);
  assert.notEqual(outcome, "timeout", "the trace never resolved — the re-offer recovery broke");
  assert.equal(outcome.status, 200, JSON.stringify(outcome.body).slice(0, 300));
  assert.notEqual(outcome.body.ranOn, "local");
  let runs = fs.existsSync(counter) ? fs.readFileSync(counter, "utf8").split("\n").filter(Boolean) : [];
  assert.equal(runs.length, 1, "the job must execute exactly once; its lost result post is re-posted, not re-run (counter lines: " + runs.length + ")");
});

// Self-scan round 3, bug 9: lib/node.js parseServer split on ":"
// and required exactly two parts, so --server ::1:8471 and
// --server [::1]:8471 both threw, even though lib/serve.js accepts
// "::1" as a loopback host; and host:99999 was accepted and then
// failed forever in the reconnect backoff loop. Bracketed and bare
// IPv6 must parse, and out-of-range ports must be rejected up front.
test("server: parseServer accepts IPv6 hosts and rejects out-of-range ports", () => {
  const { parseServer } = require("../lib/node");
  assert.deepEqual(parseServer("[::1]:8471"), { host: "::1", port: 8471 });
  assert.deepEqual(parseServer("::1:8471"), { host: "::1", port: 8471 });
  assert.deepEqual(parseServer("2001:db8::1:8471"), { host: "2001:db8::1", port: 8471 });
  assert.deepEqual(parseServer("192.168.1.5:8471"), { host: "192.168.1.5", port: 8471 });
  assert.deepEqual(parseServer("localhost:1"), { host: "localhost", port: 1 });
  assert.deepEqual(parseServer("localhost:65535"), { host: "localhost", port: 65535 });
  assert.throws(() => parseServer("host:99999"), /port must be 1-65535/);
  assert.throws(() => parseServer("host:0"), /port must be 1-65535/);
  assert.throws(() => parseServer("host:65536"), /port must be 1-65535/);
  assert.throws(() => parseServer("host:abc"), /numeric port/);
  assert.throws(() => parseServer("[::1]"), /host:port/);
  assert.throws(() => parseServer("::1"), /host:port/);
  assert.throws(() => parseServer(""), /host:port/);
});
