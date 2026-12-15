// IrohRedux local node — the laptop side of the server/node
// architecture. Connects to a phone server, registers the legs
// this machine can run, long-polls for jobs, runs each leg with
// the local CLI, and posts the result back.
//
// Node-only (built-in http). NOT bundled into dist/.
//
//   iroh node --server <host:port> [--token T]
//
// The node is a daemon: it runs until killed (SIGINT/SIGTERM stop
// it cleanly). It needs no internet — server and node talk over
// the local network only.
//
// Reconnect behaviour, all of it deliberate:
//   - A poll that returns 404 means the server forgot this node
//     (it restarted, or pruned it): re-register, then poll again.
//   - A poll that returns 401 means the token is wrong: that never
//     fixes itself, so the node logs it and exits 1.
//   - Any network error (server down, Wi-Fi drop): back off
//     1 s, 2 s, 4 s, 8 s, 16 s, then 30 s, logging each retry to
//     stderr, and re-register before polling again (the server
//     may have restarted while the node was away).
//   - A job the node cannot run (it advertised the leg, but the
//     local run failed to start) is reported to /jobs/:id/error,
//     never faked and never swallowed.
//   - A job whose result post was lost is re-offered by the
//     server on this node's next poll. The node remembers the
//     outcomes it has already produced (see `outcomes` below) and
//     re-posts the stored outcome — it never runs the same job
//     twice.
//
// The node id is hostname-pid, so two nodes on one laptop (or two
// laptops with the same hostname) never collide. The server picks
// the connected node with the fewest in-flight jobs for a leg.

"use strict";

const http = require("node:http");
const net = require("node:net");
const crypto = require("node:crypto");
const os = require("node:os");
const path = require("node:path");

const { runLeg } = require("./leg");
const { legRows } = require("./capabilities");

const BACKOFFS_MS = [1000, 2000, 4000, 8000, 16000, 30000];

function log(msg) {
  process.stderr.write("iroh node: " + msg + "\n");
}

// One HTTP request, JSON in and out. Rejects on network error,
// on a non-2xx status (with .status and .body attached), and on
// a response that is not JSON.
function request(server, method, pathname, body, token, timeoutMs, session) {
  return new Promise((resolve, reject) => {
    let payload = body === null || body === undefined ? null : JSON.stringify(body);
    let headers = { "Content-Type": "application/json" };
    if (payload !== null) headers["Content-Length"] = Buffer.byteLength(payload);
    if (token) headers["x-iroh-token"] = token;
    if (session) headers["x-iroh-session"] = session;
    let req = http.request(
      {
        host: server.host,
        port: server.port,
        path: pathname,
        method: method,
        headers: headers,
        timeout: timeoutMs,
      },
      (res) => {
        let chunks = [];
        res.on("data", (c) => chunks.push(c));
        res.on("end", () => {
          let text = Buffer.concat(chunks).toString("utf8");
          let parsed = null;
          try {
            parsed = text ? JSON.parse(text) : {};
          } catch (e) {
            let err = new Error("server returned non-JSON: " + text.slice(0, 200));
            err.status = res.statusCode;
            reject(err);
            return;
          }
          if (res.statusCode < 200 || res.statusCode >= 300) {
            let err = new Error(
              "server returned " + res.statusCode + ": " +
              ((parsed && parsed.error && parsed.error.message) || text.slice(0, 200))
            );
            err.status = res.statusCode;
            err.body = parsed;
            reject(err);
            return;
          }
          resolve(parsed);
        });
      }
    );
    req.on("timeout", () => {
      req.destroy(new Error("request timed out after " + timeoutMs + " ms"));
    });
    req.on("error", reject);
    if (payload !== null) req.write(payload);
    req.end();
  });
}

function parseServer(spec) {
  let raw = String(spec || "").trim();
  if (!raw) throw new Error("--server needs a host:port, e.g. --server 192.168.1.5:8471");
  raw = raw.replace(/^https?:\/\//, "");
  let slash = raw.indexOf("/");
  if (slash !== -1) raw = raw.slice(0, slash);
  let host;
  let portText;
  if (raw.startsWith("[")) {
    // Bracketed IPv6: [::1]:8471. lib/serve.js accepts "::1" as a
    // loopback host, so the node must be able to address it too.
    let close = raw.indexOf("]");
    if (close === -1 || raw[close + 1] !== ":" || !raw.slice(close + 2)) {
      throw new Error("--server needs a host:port, e.g. --server [::1]:8471 (got " + spec + ")");
    }
    host = raw.slice(1, close);
    portText = raw.slice(close + 2);
    if (net.isIP(host) !== 6) {
      throw new Error("--server needs a valid IPv6 host in brackets, e.g. --server [::1]:8471 (got " + spec + ")");
    }
  } else {
    // Bare host:port, or bare IPv6 with the port after the LAST
    // colon (::1:8471 -> host ::1, port 8471). Splitting on every
    // colon and requiring exactly two parts rejected both forms.
    let lastColon = raw.lastIndexOf(":");
    if (lastColon === -1) {
      throw new Error("--server needs a host:port, e.g. --server 192.168.1.5:8471 (got " + spec + ")");
    }
    host = raw.slice(0, lastColon);
    portText = raw.slice(lastColon + 1);
    if (!host || !portText || (host.indexOf(":") !== -1 && net.isIP(host) !== 6)) {
      throw new Error("--server needs a host:port, e.g. --server 192.168.1.5:8471 or --server [::1]:8471 (got " + spec + ")");
    }
  }
  if (!/^\d+$/.test(portText)) {
    throw new Error("--server needs a numeric port, e.g. --server 192.168.1.5:8471 (got " + spec + ")");
  }
  let port = Number(portText);
  if (port < 1 || port > 65535) {
    throw new Error("--server port must be 1-65535 (got " + port + " in " + spec + ")");
  }
  return { host: host, port: port };
}

async function runNode(options) {
  options = options || {};
  let server = parseServer(options.server);
  let token = options.token || null;
  let cliPath = options.cliPath || path.join(__dirname, "..", "cli", "iroh.js");
  let timeoutMs = options.timeoutMs === void 0 ? 120000 : options.timeoutMs;
  let id = os.hostname() + "-" + process.pid + "-" + crypto.randomUUID();
  let session = null;
  let heartbeatMs = 5000;
  let stopping = false;
  let longPollMs = 25000;

  function stop() {
    if (stopping) return;
    stopping = true;
    log("stopping");
    process.exit(0);
  }
  process.on("SIGINT", stop);
  process.on("SIGTERM", stop);

  async function register() {
    id = os.hostname() + "-" + process.pid + "-" + crypto.randomUUID();
    let res = await request(server, "POST", "/nodes",
      { id: id, node: process.version, legs: legRows() }, token, 15000);
    if (typeof res.session !== "string") throw new Error("server did not issue worker session");
    session = res.session;
    if (res.nodeTimeoutMs) heartbeatMs = Math.max(50, Math.min(5000, Math.floor(res.nodeTimeoutMs / 3)));
    if (res.longPollMs) longPollMs = res.longPollMs;
    return res;
  }

  function sleep(ms) {
    return new Promise((resolve) => setTimeout(resolve, ms));
  }

  // Register first, with backoff: the server may not be up yet
  // when the node starts (the phone and the laptop boot in either
  // order).
  let backoff = 0;
  for (;;) {
    if (stopping) return;
    try {
      await register();
      log("registered as " + id + " with " + server.host + ":" + server.port);
      break;
    } catch (e) {
      if (e.status === 401) {
        log("server rejected the token (401) — check --token and restart");
        process.exitCode = 1;
        return;
      }
      log("cannot register (" + e.message + ") — retrying in " + BACKOFFS_MS[backoff] + " ms");
      await sleep(BACKOFFS_MS[backoff]);
      backoff = Math.min(backoff + 1, BACKOFFS_MS.length - 1);
    }
  }

  // Outcomes of jobs this node process has already run, by job
  // id: { kind: "result", out } or { kind: "error", error }. The
  // server re-offers a still-waiting job when this node polls
  // again, which under the poll protocol happens exactly when a
  // result post was lost AFTER the run — so without this memory
  // the re-offer would execute the job a second time. With it,
  // the node re-posts the stored outcome and never re-executes.
  // Bounded (oldest outcomes dropped past the cap): a re-offer
  // whose outcome was dropped, or that arrives at a node process
  // that never ran the job, still re-runs — the server's
  // first-result-wins lease checks remain the backstop there.
  const OUTCOME_CACHE_MAX = 100;
  let outcomes = new Map();
  function rememberOutcome(id, outcome) {
    outcomes.set(id, outcome);
    while (outcomes.size > OUTCOME_CACHE_MAX) {
      outcomes.delete(outcomes.keys().next().value);
    }
  }

  // Work loop: poll, run, report, repeat.
  backoff = 0;
  for (;;) {
    if (stopping) return;
    let polled;
    try {
      polled = await request(server, "GET", "/jobs?node=" + encodeURIComponent(id),
        null, token, longPollMs + 10000, session);
      backoff = 0;
    } catch (e) {
      if (e.status === 401) {
        log("server rejected the token (401) — check --token and restart");
        process.exitCode = 1;
        return;
      }
      if (e.status === 404) {
        // The server forgot this node (restart / prune):
        // re-register and poll again.
        log("server forgot this node (404) — re-registering");
        try {
          await register();
        } catch (e2) {
          log("re-register failed (" + e2.message + ") — retrying in " + BACKOFFS_MS[backoff] + " ms");
          await sleep(BACKOFFS_MS[backoff]);
          backoff = Math.min(backoff + 1, BACKOFFS_MS.length - 1);
        }
        continue;
      }
      log("poll failed (" + e.message + ") — retrying in " + BACKOFFS_MS[backoff] + " ms");
      await sleep(BACKOFFS_MS[backoff]);
      backoff = Math.min(backoff + 1, BACKOFFS_MS.length - 1);
      // After a network error the server may have restarted, so
      // re-register before polling again.
      try {
        await register();
      } catch (e2) {
        // The next poll will 404 and re-register; keep going.
      }
      continue;
    }
    let job = polled.job;
    if (!job) continue;
    let prior = outcomes.get(job.id);
    if (prior) {
      // A re-offer of a job this node already ran: re-post the
      // stored outcome; do not run the job again.
      log("job " + job.id + " re-offered — re-posting its stored outcome, not re-running it");
      try {
        if (prior.kind === "result") {
          await request(server, "POST", "/jobs/" + job.id + "/result",
            { lease: job.lease, result: prior.out }, token, 15000, session);
        } else {
          await request(server, "POST", "/jobs/" + job.id + "/error",
            { lease: job.lease, error: prior.error }, token, 15000, session);
        }
        outcomes.delete(job.id);
        log("job " + job.id + " done (stored outcome accepted)");
      } catch (e) {
        log("could not re-post job " + job.id + " outcome: " + e.message);
      }
      continue;
    }
    log("job " + job.id + " (" + job.operation + " " + job.language + ")");
    let out;
    let heartbeat = setInterval(() => { request(server, "GET", "/heartbeat?node=" + encodeURIComponent(id), null, token, 5000, session).catch(e => log("heartbeat failed: " + e.message)); }, heartbeatMs);
    heartbeat.unref();
    try {
      out = await runLeg({
        operation: job.operation,
        language: job.language,
        code: job.code,
        events: job.events,
        from: job.from,
        to: job.to,
        includeEvents: job.includeEvents,
        cliPath: cliPath,
        timeoutMs: timeoutMs,
      });
    } catch (e) {
      // runLeg resolves rather than rejects, so this is a bug in
      // the runner itself — report it as a job failure, honestly.
      // The outcome is remembered first: if this report is lost,
      // the server's re-offer re-posts it instead of re-running.
      let jobError = { type: "error", name: "Error", message: "node failed to run the job: " + (e.message || String(e)) };
      rememberOutcome(job.id, { kind: "error", error: jobError });
      try {
        await request(server, "POST", "/jobs/" + job.id + "/error",
          { lease: job.lease, error: jobError },
          token, 15000, session);
        outcomes.delete(job.id);
      } catch (e2) {
        log("could not report job " + job.id + " failure: " + e2.message);
      }
      continue;
    } finally { clearInterval(heartbeat); }
    // Remember the outcome BEFORE posting it: if the post is
    // lost, the job stays waiting, the server re-offers it on the
    // next poll, and the stored outcome is re-posted — the job
    // itself never runs twice.
    rememberOutcome(job.id, { kind: "result", out: out });
    try {
      await request(server, "POST", "/jobs/" + job.id + "/result",
        { lease: job.lease, result: out }, token, 15000, session);
      outcomes.delete(job.id);
      log("job " + job.id + " done (" + (out.error ? "error: " + out.error.message : "ok") + ")");
    } catch (e) {
      // The server may have given up on the job (timeout) — the
      // result has nowhere to go. Log it and move on.
      log("could not return job " + job.id + " result: " + e.message);
    }
  }
}

module.exports = { runNode, parseServer };
