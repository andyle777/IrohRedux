// iroh_translate_js.hpp — C++ port of the translator's
// JavaScript-out legs (src/translate.js: translateFromJS with
// makeJSEmitter): JavaScript -> Python and JavaScript -> C++.
//
// Strategy (the slice-2 precedent, documented in the run-4
// report): the JS implementation consumes an acorn AST plus
// tracer evidence. The port obtains both the same way slice 2
// obtained Python's AST — by invoking the host tool. A small
// Node helper (embedded below) parses the source with the repo's
// own acorn (same options and module fallback as utils.parse)
// and, unless evidence is 'none', runs the program through the
// repo's public Iroh.trace() — the same createTraceRun machinery
// translateFromJS drives through runInternals — with console
// output silenced and process.exit stubbed to the __iroh_end
// sentinel, exactly as translateFromJS sets the run up. The
// helper prints { ast, parseError, events, evidenceError } as
// JSON; everything downstream of the AST + events (buildTraceEnv,
// inferType, precedence, the emitters, the verify block) is
// native C++ in this header, behaviour-for-behaviour with the JS.
//
// The helper needs the repo root (for node_modules/acorn and
// dist/iroh-node.js): JsOptions.repoRoot, else $IROH_REPO_ROOT,
// else the current directory. node must be on PATH.

#pragma once

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "iroh.hpp"
#include "iroh_translate.hpp"

namespace iroh {
namespace translate {

// Type hints (options.types in JS): per-function parameter /
// return C++ types and per-variable C++ types.
struct FuncHint {
  bool hasParams = false;
  std::vector<std::string> params;
  bool hasReturns = false;
  std::string returns;
};

struct TypeHints {
  std::map<std::string, FuncHint> functions;
  std::map<std::string, std::string> variables;
};

struct JsOptions {
  std::string repoRoot;  // "" => $IROH_REPO_ROOT, else cwd
  bool evidenceSet = false;
  std::string evidence;  // "trace" | "none"
  bool verifySet = false;
  bool verify = true;
  bool hasTypes = false;
  TypeHints types;
};

namespace detail {

// Json value builders (Json is a bare aggregate over a variant).
inline Json mkJsonString(const std::string& s) {
  Json j;
  j.value = s;
  return j;
}
inline Json mkJsonArray(Json::Array a) {
  Json j;
  j.value = std::move(a);
  return j;
}

// ------------------------------------------------------------------
// Subprocess capture with an optional timeout (verify's 10 s cap).
// ------------------------------------------------------------------

struct JsCapture {
  bool spawnFailed = false;
  int spawnErrno = 0;
  bool timedOut = false;
  bool exited = false;  // false => killed by a signal
  int exitCode = 0;
  std::string out;
  std::string err;
};

inline JsCapture runCaptureTimeout(const std::vector<std::string>& argv,
                                   const std::string& input, int timeoutMs) {
  static const bool kSigpipeIgnored = [] {
    std::signal(SIGPIPE, SIG_IGN);
    return true;
  }();
  (void)kSigpipeIgnored;
  JsCapture res;
  int inPipe[2], outPipe[2], errPipe[2], execPipe[2];
  if (::pipe(inPipe) != 0 || ::pipe(outPipe) != 0 || ::pipe(errPipe) != 0 ||
      ::pipe(execPipe) != 0) {
    res.spawnFailed = true;
    res.spawnErrno = errno;
    return res;
  }
  ::fcntl(execPipe[1], F_SETFD, FD_CLOEXEC);
  pid_t pid = ::fork();
  if (pid < 0) {
    res.spawnFailed = true;
    res.spawnErrno = errno;
    return res;
  }
  if (pid == 0) {
    ::dup2(inPipe[0], 0);
    ::dup2(outPipe[1], 1);
    ::dup2(errPipe[1], 2);
    ::close(inPipe[0]);
    ::close(inPipe[1]);
    ::close(outPipe[0]);
    ::close(outPipe[1]);
    ::close(errPipe[0]);
    ::close(errPipe[1]);
    ::close(execPipe[0]);
    std::vector<char*> cargv;
    cargv.reserve(argv.size() + 1);
    for (const std::string& a : argv) {
      cargv.push_back(const_cast<char*>(a.c_str()));
    }
    cargv.push_back(nullptr);
    ::execvp(cargv[0], cargv.data());
    int e = errno;
    const char* p = reinterpret_cast<const char*>(&e);
    size_t left = sizeof(e);
    while (left > 0) {
      ssize_t w = ::write(execPipe[1], p, left);
      if (w <= 0) break;
      p += w;
      left -= static_cast<size_t>(w);
    }
    ::_exit(127);
  }
  ::close(inPipe[0]);
  ::close(outPipe[1]);
  ::close(errPipe[1]);
  ::close(execPipe[1]);
  int childErr = 0;
  ssize_t got = ::read(execPipe[0], &childErr, sizeof(childErr));
  ::close(execPipe[0]);
  if (got == static_cast<ssize_t>(sizeof(childErr))) {
    ::close(inPipe[1]);
    ::close(outPipe[0]);
    ::close(errPipe[0]);
    ::waitpid(pid, nullptr, 0);
    res.spawnFailed = true;
    res.spawnErrno = childErr;
    return res;
  }
  // Poll loop: feed stdin, drain stdout/stderr, enforce deadline.
  ::fcntl(inPipe[1], F_SETFL, O_NONBLOCK);
  ::fcntl(outPipe[0], F_SETFL, O_NONBLOCK);
  ::fcntl(errPipe[0], F_SETFL, O_NONBLOCK);
  size_t written = 0;
  bool inOpen = true, outOpen = true, errOpen = true;
  if (input.empty()) {
    ::close(inPipe[1]);
    inOpen = false;
  }
  const long long deadline =
      timeoutMs > 0 ? static_cast<long long>(::time(nullptr)) * 1000 + timeoutMs
                    : -1;
  char buf[16384];
  while (outOpen || errOpen || inOpen) {
    long long now = static_cast<long long>(::time(nullptr)) * 1000;
    if (deadline > 0 && now >= deadline) {
      res.timedOut = true;
      ::kill(pid, SIGKILL);
      break;
    }
    struct pollfd fds[3];
    nfds_t nf = 0;
    int inIdx = -1, outIdx = -1, errIdx = -1;
    if (inOpen) {
      inIdx = static_cast<int>(nf);
      fds[nf].fd = inPipe[1];
      fds[nf].events = POLLOUT;
      fds[nf].revents = 0;
      ++nf;
    }
    if (outOpen) {
      outIdx = static_cast<int>(nf);
      fds[nf].fd = outPipe[0];
      fds[nf].events = POLLIN;
      fds[nf].revents = 0;
      ++nf;
    }
    if (errOpen) {
      errIdx = static_cast<int>(nf);
      fds[nf].fd = errPipe[0];
      fds[nf].events = POLLIN;
      fds[nf].revents = 0;
      ++nf;
    }
    int slice = 100;
    if (deadline > 0) {
      long long remain = deadline - now;
      if (remain < slice) slice = static_cast<int>(remain > 0 ? remain : 0);
    }
    int ready = ::poll(fds, nf, slice);
    if (ready < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (inIdx >= 0 && (fds[inIdx].revents & (POLLOUT | POLLERR | POLLHUP))) {
      if (fds[inIdx].revents & POLLOUT) {
        ssize_t w = ::write(inPipe[1], input.data() + written,
                            input.size() - written);
        if (w > 0) written += static_cast<size_t>(w);
        if (w <= 0 || written >= input.size()) {
          ::close(inPipe[1]);
          inOpen = false;
        }
      } else {
        ::close(inPipe[1]);
        inOpen = false;
      }
    }
    if (outIdx >= 0 && (fds[outIdx].revents & (POLLIN | POLLERR | POLLHUP))) {
      ssize_t n = ::read(outPipe[0], buf, sizeof(buf));
      if (n > 0) {
        res.out.append(buf, static_cast<size_t>(n));
      } else if (n == 0 || (n < 0 && errno != EAGAIN)) {
        ::close(outPipe[0]);
        outOpen = false;
      }
    }
    if (errIdx >= 0 && (fds[errIdx].revents & (POLLIN | POLLERR | POLLHUP))) {
      ssize_t n = ::read(errPipe[0], buf, sizeof(buf));
      if (n > 0) {
        res.err.append(buf, static_cast<size_t>(n));
      } else if (n == 0 || (n < 0 && errno != EAGAIN)) {
        ::close(errPipe[0]);
        errOpen = false;
      }
    }
  }
  if (inOpen) ::close(inPipe[1]);
  if (outOpen) ::close(outPipe[0]);
  if (errOpen) ::close(errPipe[0]);
  int status = 0;
  ::waitpid(pid, &status, 0);
  if (WIFEXITED(status)) {
    res.exited = true;
    res.exitCode = WEXITSTATUS(status);
  }
  return res;
}

// ------------------------------------------------------------------
// JS number / JSON formatting (ECMAScript semantics).
// ------------------------------------------------------------------

// ECMAScript Number::toString: shortest round-trip digits, then
// the point placed per the spec rules (the same algorithm the
// emitted __iroh_jsnum helpers implement).
inline std::string jsNumToString(double v) {
  if (std::isnan(v)) return "NaN";
  if (std::isinf(v)) return v > 0 ? "Infinity" : "-Infinity";
  if (v == 0) return "0";
  bool neg = v < 0;
  if (neg) v = -v;
  std::string digits;
  long k = 0;
  char buf[64];
  for (int p = 1; p <= 17; ++p) {
    std::snprintf(buf, sizeof(buf), "%.*e", p - 1, v);
    std::string s(buf);
    size_t epos = s.find('e');
    long e = std::stol(s.substr(epos + 1));
    std::string d;
    d += s[0];
    size_t dot = s.find('.');
    if (dot != std::string::npos) {
      for (size_t j = dot + 1; j < epos; ++j) d += s[j];
    }
    while (d.size() > 1 && d[d.size() - 1] == '0') d.pop_back();
    if (std::strtod(buf, nullptr) == v) {
      digits = d;
      k = e + 1;
      break;
    }
  }
  if (digits.empty()) {
    std::snprintf(buf, sizeof(buf), "%.17g", v);
    return (neg ? "-" : "") + std::string(buf);
  }
  long n = static_cast<long>(digits.size());
  std::string out = neg ? "-" : "";
  if (k > 0 && k <= n && n <= 21) {
    out += digits.substr(0, static_cast<size_t>(k));
    if (k < n) {
      out += ".";
      out += digits.substr(static_cast<size_t>(k));
    }
  } else if (n < k && k <= 21) {
    out += digits;
    for (long i = 0; i < k - n; ++i) out += "0";
  } else if (k > -6 && k <= 0) {
    out += "0.";
    for (long i = 0; i < -k; ++i) out += "0";
    out += digits;
  } else {
    out += digits.substr(0, 1);
    if (n > 1) {
      out += ".";
      out += digits.substr(1);
    }
    out += "e";
    out += (k - 1 >= 0 ? "+" : "-");
    out += std::to_string(k - 1 >= 0 ? k - 1 : -(k - 1));
  }
  return out;
}

// JSON.stringify for the values the JS-out legs serialize (string
// literals, assumption evidence): short escapes for the named
// control characters, \u00XX for the rest below 0x20, numbers via
// jsNumToString, object keys in order.
inline bool jIsNonfiniteMarker(const Json& v);  // defined below

inline std::string jsJsonStringify(const Json& v) {
  // JSON.stringify renders non-finite numbers as null.
  if (jIsNonfiniteMarker(v)) return "null";
  if (v.is_null()) return "null";
  if (v.is_bool()) return v.as_bool() ? "true" : "false";
  if (v.is_number()) return jsNumToString(v.as_number());
  if (v.is_string()) {
    const std::string& s = v.as_string();
    std::string out = "\"";
    for (char ch : s) {
      unsigned char c = static_cast<unsigned char>(ch);
      switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
          if (c < 0x20) {
            char tmp[8];
            std::snprintf(tmp, sizeof(tmp), "\\u%04x", c);
            out += tmp;
          } else {
            out += ch;
          }
      }
    }
    out += "\"";
    return out;
  }
  if (v.is_array()) {
    std::string out = "[";
    bool first = true;
    for (const Json& e : v.as_array()) {
      if (!first) out += ",";
      first = false;
      out += jsJsonStringify(e);
    }
    out += "]";
    return out;
  }
  std::string out = "{";
  bool first = true;
  for (const auto& kv : v.as_object()) {
    if (!first) out += ",";
    first = false;
    out += jsJsonStringify(mkJsonString(kv.first));
    out += ":";
    out += jsJsonStringify(kv.second);
  }
  out += "}";
  return out;
}

inline std::string jsQuoted(const std::string& s) {
  return jsJsonStringify(mkJsonString(s));
}

// ------------------------------------------------------------------
// Acorn AST accessors over Json.
// ------------------------------------------------------------------

inline const Json& jGet(const Json& node, const char* key) {
  static const Json kNull;
  if (!node.is_object()) return kNull;
  for (const auto& kv : node.as_object()) {
    if (kv.first == key) return kv.second;
  }
  return kNull;
}

inline bool jHas(const Json& node, const char* key) {
  if (!node.is_object()) return false;
  for (const auto& kv : node.as_object()) {
    if (kv.first == key) return true;
  }
  return false;
}

inline std::string jType(const Json& node) {
  const Json& t = jGet(node, "type");
  return t.is_string() ? t.as_string() : std::string();
}

inline std::string jStr(const Json& node, const char* key) {
  const Json& v = jGet(node, key);
  return v.is_string() ? v.as_string() : std::string();
}

inline const std::vector<Json>& jArr(const Json& node, const char* key) {
  static const std::vector<Json> kEmpty;
  const Json& v = jGet(node, key);
  return v.is_array() ? v.as_array() : kEmpty;
}

// The helper marks acorn BigInt literal values (JSON.stringify
// cannot carry them) as {"__iroh_bigint": "..."}.
inline bool jIsBigintMarker(const Json& v) {
  return v.is_object() && v.as_object().size() == 1 &&
         v.as_object()[0].first == "__iroh_bigint";
}

// ...and non-finite traced numbers (Infinity / NaN), which
// JSON.stringify would otherwise flatten to null, losing the
// "double" typing the JS side sees in-process.
inline bool jIsNonfiniteMarker(const Json& v) {
  return v.is_object() && v.as_object().size() == 1 &&
         v.as_object()[0].first == "__iroh_nonfinite";
}

// ------------------------------------------------------------------
// The Node helper: acorn parse + tracer evidence (see header).
// ------------------------------------------------------------------

inline const char* jsAstEvidenceHelper() {
  return R"HELPER("use strict";
var fs = require("fs");
var root = process.argv[2];
var evidenceMode = process.argv[3] || "trace";
var acorn = require(root + "/node_modules/acorn");
var Iroh = require(root + "/dist/iroh-node.js");
var code = fs.readFileSync(0, "utf8");
function replacer(key, value) {
  if (typeof value === "bigint") return { "__iroh_bigint": value.toString() };
  if (typeof value === "number" && !isFinite(value)) return { "__iroh_nonfinite": String(value) };
  return value;
}
var out = { ast: null, parseError: null, events: [], evidenceError: null, evidenceSkipped: false };
try {
  out.ast = acorn.parse(code, { ecmaVersion: "latest", allowHashBang: true });
} catch (e) {
  if (e instanceof SyntaxError && (e.message.indexOf("may appear only with 'sourceType: module'") !== -1 || e.message.indexOf("outside a module") !== -1)) {
    try {
      out.ast = acorn.parse(code, { ecmaVersion: "latest", allowHashBang: true, sourceType: "module" });
    } catch (e2) {
      out.parseError = e.message;
    }
  } else {
    out.parseError = (e && e.message) || String(e);
  }
}
if (out.ast && evidenceMode !== "trace") {
  out.evidenceSkipped = true;
} else if (out.ast) {
  var methods = ["log", "info", "debug", "dir", "dirxml", "table", "time", "timeEnd", "timeLog", "count", "countReset", "group", "groupCollapsed", "groupEnd", "clear"];
  var saved = {};
  methods.forEach(function (m) { if (typeof console[m] === "function") { saved[m] = console[m]; console[m] = function () {}; } });
  var savedWrite = process.stdout.write;
  process.stdout.write = function () { return true; };
  var savedExit = process.exit;
  process.exit = function (c) { var err = new Error("__iroh_end"); err.__iroh_end = true; err.__iroh_exit_code = c; throw err; };
  try {
    var res = Iroh.trace(code, {});
    out.events = res.events || [];
  } catch (e) {
    if (e && e.__iroh_end) {
      out.events = e.events || [];
    } else {
      out.evidenceError = (e && e.message) || String(e);
      out.events = [];
    }
  } finally {
    methods.forEach(function (m) { if (saved[m]) console[m] = saved[m]; });
    process.stdout.write = savedWrite;
    process.exit = savedExit;
  }
}
process.stdout.write(JSON.stringify(out, replacer) + "\n");
)HELPER";
}

struct JsHelperResult {
  Json ast;             // null when parseError is set
  std::string parseError;
  bool hasParseError = false;
  Json events;          // array (empty when evidence failed/skipped)
  std::string evidenceError;
  bool hasEvidenceError = false;
};

inline std::string resolveRepoRoot(const JsOptions& options) {
  if (!options.repoRoot.empty()) return options.repoRoot;
  const char* env = std::getenv("IROH_REPO_ROOT");
  if (env && *env) return env;
  return ".";
}

inline JsHelperResult runJsHelper(const std::string& code,
                                  const std::string& evidenceMode,
                                  const JsOptions& options) {
  std::string root = resolveRepoRoot(options);
  const char* tmp = std::getenv("TMPDIR");
  std::string dir = tmp ? tmp : "/tmp";
  std::string file = dir + "/iroh_js_helper_" +
                     std::to_string(static_cast<long long>(::getpid())) + ".js";
  {
    std::FILE* f = std::fopen(file.c_str(), "wb");
    if (!f) {
      throw std::runtime_error("Iroh.translate: could not write the JS helper");
    }
    std::fputs(jsAstEvidenceHelper(), f);
    std::fclose(f);
  }
  JsCapture cap = runCaptureTimeout({"node", file, root, evidenceMode}, code, 0);
  if (cap.spawnFailed) {
    if (cap.spawnErrno == ENOENT) {
      throw std::runtime_error(
          "Iroh.translate: node was not found on PATH (needed to parse "
          "JavaScript source and gather trace evidence)");
    }
    throw std::runtime_error("Iroh.translate: could not run node: " +
                             std::string(std::strerror(cap.spawnErrno)));
  }
  if (!cap.exited || cap.exitCode != 0) {
    std::string last;
    size_t pos = 0;
    while (pos <= cap.err.size()) {
      size_t nl = cap.err.find('\n', pos);
      std::string line = cap.err.substr(
          pos, nl == std::string::npos ? std::string::npos : nl - pos);
      bool blank = true;
      for (char c : line) {
        if (c != ' ' && c != '\t' && c != '\r') blank = false;
      }
      if (!blank) last = line;
      if (nl == std::string::npos) break;
      pos = nl + 1;
    }
    throw std::runtime_error("Iroh.translate: the JS helper failed: " + last);
  }
  Json doc = iroh::detail::JsonParser(cap.out).parse();
  JsHelperResult res;
  const Json& ast = jGet(doc, "ast");
  const Json& perr = jGet(doc, "parseError");
  if (perr.is_string()) {
    res.hasParseError = true;
    res.parseError = perr.as_string();
  } else {
    res.ast = ast;
  }
  res.events = jGet(doc, "events");
  const Json& eerr = jGet(doc, "evidenceError");
  if (eerr.is_string()) {
    res.hasEvidenceError = true;
    res.evidenceError = eerr.as_string();
  }
  return res;
}

// ------------------------------------------------------------------
// Trace evidence environment (buildTraceEnv / cppTypeOfValue).
// ------------------------------------------------------------------

inline bool isIdentifierName(const std::string& s) {
  if (s.empty()) return false;
  auto isStart = [](char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' ||
           c == '$';
  };
  auto isPart = [&](char c) {
    return isStart(c) || (c >= '0' && c <= '9');
  };
  if (!isStart(s[0])) return false;
  for (size_t i = 1; i < s.size(); ++i) {
    if (!isPart(s[i])) return false;
  }
  return true;
}

inline bool jsIsIntegerNumber(double v) {
  return std::isfinite(v) && std::trunc(v) == v;
}

// cppTypeOfValue: C++ type of a traced (safeValue-serialized)
// runtime value; nullopt when unknown.
inline std::optional<std::string> cppTypeOfValue(const Json& value) {
  if (jIsNonfiniteMarker(value)) {
    // In JS the value is a number; Number.isInteger(NaN / Infinity)
    // is false, so the type is "double".
    return std::string("double");
  }
  if (value.is_number()) {
    return jsIsIntegerNumber(value.as_number()) ? "int" : "double";
  }
  if (value.is_string()) {
    const std::string& s = value.as_string();
    if (s.rfind("[Function ", 0) == 0 || s == "[Object]" ||
        s == "[Circular]" || s == "[Promise]" || s == "[Unserializable]") {
      return std::nullopt;
    }
    return std::string("std::string");
  }
  if (value.is_bool()) return std::string("bool");
  if (value.is_array()) {
    if (value.as_array().empty()) return std::nullopt;
    std::optional<std::string> inner = cppTypeOfValue(value.as_array()[0]);
    if (inner) return "std::vector<" + *inner + ">";
    return std::nullopt;
  }
  return std::nullopt;
}

struct TraceVar {
  Json value;
  std::optional<std::string> type;
};

struct TraceFunc {
  bool hasArgs = false;
  std::vector<Json> args;  // first call's arguments
  std::vector<std::vector<Json>> calls;
  bool hasReturn = false;
  Json firstReturn;
  std::vector<Json> returnValues;
};

struct TraceEnv {
  std::map<std::string, TraceVar> vars;
  std::map<std::string, TraceFunc> funcs;
  std::set<std::string> called;
  // hash (stringified) -> {trueCount, falseCount}
  std::map<std::string, std::pair<long, long>> ifOutcomes;
};

inline TraceEnv buildTraceEnv(const Json& events) {
  TraceEnv env;
  if (!events.is_array()) return env;
  for (const Json& e : events.as_array()) {
    std::string ev = jStr(e, "event");
    if (ev == "VAR_INIT") {
      std::string name = jStr(e, "name");
      if (!name.empty() && jHas(e, "value")) {
        if (!env.vars.count(name)) {
          env.vars[name] = {jGet(e, "value"), cppTypeOfValue(jGet(e, "value"))};
        }
      }
    } else if (ev == "ASSIGN") {
      std::string object = jStr(e, "object");
      if (isIdentifierName(object) && jHas(e, "value")) {
        if (!env.vars.count(object)) {
          env.vars[object] = {jGet(e, "value"),
                              cppTypeOfValue(jGet(e, "value"))};
        }
      }
    } else if (ev == "FUNCTION_CALL") {
      std::string name = jStr(e, "name");
      if (jStr(e, "trigger") == "before" && !name.empty()) {
        env.called.insert(name);
        // JS: the entry's args are set only when this call CREATES
        // the entry; an entry created earlier by a FUNCTION_RETURN
        // keeps args null.
        bool fresh = env.funcs.find(name) == env.funcs.end();
        TraceFunc& f = env.funcs[name];
        std::vector<Json> callArgs;
        const Json& a = jGet(e, "arguments");
        if (a.is_array()) callArgs = a.as_array();
        if (fresh) {
          f.hasArgs = true;
          f.args = callArgs;
        }
        f.calls.push_back(callArgs);
      }
    } else if (ev == "FUNCTION_RETURN") {
      std::string name = jStr(e, "name");
      if (!name.empty()) {
        TraceFunc& f = env.funcs[name];
        if (jHas(e, "return")) {
          f.returnValues.push_back(jGet(e, "return"));
          if (!f.hasReturn) {
            f.hasReturn = true;
            f.firstReturn = jGet(e, "return");
          }
        }
      }
    } else if (ev == "IF_TEST") {
      std::string key = jsJsonStringify(jGet(e, "hash"));
      std::pair<long, long>& g = env.ifOutcomes[key];
      const Json& v = jGet(e, "value");
      if (v.is_bool()) {
        if (v.as_bool()) {
          g.first += 1;
        } else {
          g.second += 1;
        }
      }
    }
  }
  return env;
}

// ------------------------------------------------------------------
// Type context + static inference (inferType / precedence).
// ------------------------------------------------------------------

struct ParamConflict {
  long index;
  std::string first;
  std::string other;
  long call;
};

struct FuncCtx {
  bool hasParams = false;
  std::vector<std::optional<std::string>> params;
  std::optional<std::string> returns;
  bool hasArgs = false;
  Json args;  // first call's arguments array (evidence)
  bool hasReturnValue = false;
  Json returnValue;
  std::string paramsFrom;   // "", "trace", "hint"
  std::string returnsFrom;  // "", "trace", "hint"
  std::vector<ParamConflict> paramsConflict;
  bool hasReturnsConflict = false;
  std::string rcFirst;
  std::string rcOther;
  long rcCall = 0;
  long callCount = 0;
  long returnCount = 0;
};

struct TypeCtx {
  std::map<std::string, std::string> vars;
  std::map<std::string, FuncCtx> funcs;
};

inline std::optional<std::string> inferType(const Json& node,
                                            const TypeCtx& ctx,
                                            bool* poison = nullptr);

inline long precedenceOf(const Json& node) {
  std::string t = jType(node);
  if (t.empty()) return 16;
  if (t == "AssignmentExpression") return 1;
  if (t == "ConditionalExpression") return 2;
  if (t == "LogicalExpression") {
    return jStr(node, "operator") == "||" ? 3 : 4;
  }
  if (t == "BinaryExpression") {
    std::string op = jStr(node, "operator");
    if (op == "|") return 5;
    if (op == "^") return 6;
    if (op == "&") return 7;
    if (op == "==" || op == "!=" || op == "===" || op == "!==") return 8;
    if (op == "<" || op == ">" || op == "<=" || op == ">=" || op == "in" ||
        op == "instanceof") {
      return 9;
    }
    if (op == "<<" || op == ">>" || op == ">>>") return 10;
    if (op == "+" || op == "-") return 11;
    if (op == "*" || op == "/" || op == "%") return 12;
    if (op == "**") return 13;
    return 12;
  }
  if (t == "UnaryExpression" || t == "UpdateExpression") return 14;
  if (t == "CallExpression" || t == "MemberExpression") return 15;
  return 16;
}

inline std::optional<std::string> inferType(const Json& node,
                                            const TypeCtx& ctx,
                                            bool* poison) {
  std::string t = jType(node);
  if (t.empty()) return std::nullopt;
  if (t == "Literal") {
    const Json& v = jGet(node, "value");
    if (v.is_number()) {
      double d = v.as_number();
      bool safeInt = std::isfinite(d) && std::trunc(d) == d &&
                     std::fabs(d) <= 9007199254740991.0;
      return safeInt ? "int" : "double";
    }
    if (v.is_string()) return std::string("std::string");
    if (v.is_bool()) return std::string("bool");
    return std::nullopt;
  }
  if (t == "Identifier") {
    auto it = ctx.vars.find(jStr(node, "name"));
    return it != ctx.vars.end() ? std::optional<std::string>(it->second)
                                : std::nullopt;
  }
  if (t == "ArrayExpression") {
    const std::vector<Json>& els = jArr(node, "elements");
    if (els.empty()) return std::nullopt;
    std::optional<std::string> inner = inferType(els[0], ctx, poison);
    if (inner) return "std::vector<" + *inner + ">";
    return std::nullopt;
  }
  if (t == "TemplateLiteral") return std::string("std::string");
  if (t == "BinaryExpression" || t == "LogicalExpression") {
    std::string op = jStr(node, "operator");
    if (op == "==" || op == "!=" || op == "===" || op == "!==" || op == "<" ||
        op == ">" || op == "<=" || op == ">=" || op == "&&" || op == "||" ||
        op == "in" || op == "instanceof") {
      return std::string("bool");
    }
    const Json& left = jGet(node, "left");
    const Json& right = jGet(node, "right");
    if (op == "+") {
      std::optional<std::string> lt = inferType(left, ctx, poison);
      std::optional<std::string> rt = inferType(right, ctx, poison);
      if ((lt && *lt == "std::string") || (rt && *rt == "std::string")) {
        return std::string("std::string");
      }
    }
    std::optional<std::string> lt = inferType(left, ctx, poison);
    std::optional<std::string> rt = inferType(right, ctx, poison);
    if (!lt || !rt) return std::nullopt;
    if (*lt == "double" || *rt == "double") return std::string("double");
    if (*lt == "int" && *rt == "int") return std::string("int");
    return std::nullopt;
  }
  if (t == "UnaryExpression") {
    std::string op = jStr(node, "operator");
    if (op == "!") return std::string("bool");
    if (op == "-" || op == "+") return inferType(jGet(node, "argument"), ctx, poison);
    return std::nullopt;
  }
  if (t == "UpdateExpression") return inferType(jGet(node, "argument"), ctx, poison);
  if (t == "AssignmentExpression") return inferType(jGet(node, "right"), ctx, poison);
  if (t == "ConditionalExpression") {
    std::optional<std::string> ct = inferType(jGet(node, "consequent"), ctx, poison);
    std::optional<std::string> at = inferType(jGet(node, "alternate"), ctx, poison);
    if (ct && at && *ct == *at) return ct;
    return std::nullopt;
  }
  if (t == "SequenceExpression") {
    const std::vector<Json>& es = jArr(node, "expressions");
    if (es.empty()) return std::nullopt;
    return inferType(es.back(), ctx, poison);
  }
  if (t == "CallExpression") {
    const Json& callee = jGet(node, "callee");
    if (jType(callee) == "Identifier") {
      if (poison) {
        // The IrohScript/BASIC emitter's ctx has no funcs map in
        // JS, so inferType throws here and the caller catches it
        // as "no type"; the poison flag carries that signal.
        *poison = true;
        return std::nullopt;
      }
      std::string name = jStr(callee, "name");
      auto it = ctx.funcs.find(name);
      if (it != ctx.funcs.end() && it->second.returns) {
        return it->second.returns;
      }
      if (name == "String") return std::string("std::string");
      if (name == "Number" || name == "parseFloat") {
        return std::string("double");
      }
      if (name == "parseInt") return std::string("int");
      if (name == "Boolean") return std::string("bool");
      if (name == "__iroh_jsdiv") return std::string("double");
    }
    if (jType(callee) == "MemberExpression") {
      const Json& obj = jGet(callee, "object");
      if (jType(obj) == "Identifier" && jStr(obj, "name") == "Math") {
        std::string prop = jStr(jGet(callee, "property"), "name");
        if (prop == "floor" || prop == "ceil" || prop == "round" ||
            prop == "trunc") {
          return std::string("int");
        }
        if (prop == "pow" || prop == "sqrt" || prop == "abs" ||
            prop == "max" || prop == "min") {
          return std::string("double");
        }
      }
    }
    return std::nullopt;
  }
  if (t == "MemberExpression") {
    const Json& prop = jGet(node, "property");
    if ((jType(prop) == "Identifier" && jStr(prop, "name") == "length") ||
        (jType(prop) == "Literal" && jGet(prop, "value").is_string() &&
         jGet(prop, "value").as_string() == "length")) {
      return std::string("int");
    }
    return std::nullopt;
  }
  return std::nullopt;
}

// ------------------------------------------------------------------
// makeJSEmitter: JavaScript -> Python / C++ (one target-
// parameterized emitter in JS; the same here).
// ------------------------------------------------------------------

struct JsCounts {
  long functions = 0;
  long loops = 0;
  long conditionals = 0;
  long variables = 0;
  long outputs = 0;
};

struct JsNeeds {
  bool math = false;
  bool random = false;
  bool cmath = false;
  bool algorithm = false;
  bool stdexcept = false;
  bool cstdlib = false;
  bool sysexit = false;
  bool vectorHelper = false;
  bool unsupportedHelper = false;
  bool cout = false;
  bool jsmod = false;
  bool jsnum = false;
  bool jsbool = false;
  bool jsdiv = false;
};

inline std::string joinLines(const std::vector<std::string>& lines,
                             const std::string& sep) {
  std::string out;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (i) out += sep;
    out += lines[i];
  }
  return out;
}

inline bool startsWith(const std::string& s, const std::string& prefix) {
  return s.rfind(prefix, 0) == 0;
}

class JsEmitter {
 public:
  JsEmitter(const std::string& target, Report& report, const TraceEnv& env,
            const TypeHints* hints)
      : isPy_(target == "python"), report_(report), hints_(hints) {
    for (const auto& kv : env.vars) {
      if (kv.second.type) ctx_.vars[kv.first] = *kv.second.type;
    }
    for (const auto& kv : env.funcs) {
      const TraceFunc& f = kv.second;
      FuncCtx entry;
      if (f.hasArgs) {
        entry.hasParams = true;
        for (const Json& a : f.args) {
          entry.params.push_back(cppTypeOfValue(a));
        }
        for (size_t jj = 0; jj < entry.params.size(); ++jj) {
          for (size_t kk = 1; kk < f.calls.size(); ++kk) {
            std::optional<std::string> t;
            if (jj < f.calls[kk].size()) t = cppTypeOfValue(f.calls[kk][jj]);
            if (t && entry.params[jj] && *t != *entry.params[jj]) {
              entry.paramsConflict.push_back({static_cast<long>(jj),
                                              *entry.params[jj], *t,
                                              static_cast<long>(kk)});
              break;
            }
          }
        }
      }
      if (f.returnValues.size() > 1) {
        std::optional<std::string> first = cppTypeOfValue(f.returnValues[0]);
        for (size_t kk = 1; kk < f.returnValues.size(); ++kk) {
          std::optional<std::string> t = cppTypeOfValue(f.returnValues[kk]);
          if (t && first && *t != *first) {
            entry.hasReturnsConflict = true;
            entry.rcFirst = *first;
            entry.rcOther = *t;
            entry.rcCall = static_cast<long>(kk);
            break;
          }
        }
      }
      if (f.hasReturn) entry.returns = cppTypeOfValue(f.firstReturn);
      if (f.hasArgs) {
        entry.hasArgs = true;
        Json arr;
        arr.value = Json::Array(f.args.begin(), f.args.end());
        entry.args = arr;
      }
      if (f.hasReturn) {
        entry.hasReturnValue = true;
        entry.returnValue = f.firstReturn;
      }
      entry.paramsFrom = f.hasArgs ? "trace" : "";
      entry.returnsFrom = f.hasReturn ? "trace" : "";
      entry.callCount = static_cast<long>(f.calls.size());
      entry.returnCount = static_cast<long>(f.returnValues.size());
      ctx_.funcs[kv.first] = entry;
    }
    if (hints_) {
      for (const auto& kv : hints_->functions) {
        FuncCtx& entry = ctx_.funcs[kv.first];
        if (kv.second.hasParams) {
          entry.hasParams = true;
          entry.params.clear();
          for (const std::string& p : kv.second.params) entry.params.push_back(p);
          entry.paramsFrom = "hint";
        }
        if (kv.second.hasReturns) {
          entry.returns = kv.second.returns;
          entry.returnsFrom = "hint";
        }
      }
      for (const auto& kv : hints_->variables) {
        ctx_.vars[kv.first] = kv.second;
      }
    }
  }

  struct Out {
    std::string text;
    JsCounts counts;
  };

  Out run(const Json& ast) {
    std::vector<Json> fns;
    std::vector<Json> rest;
    for (const Json& s : jArr(ast, "body")) {
      if (jType(s) == "FunctionDeclaration") {
        fns.push_back(s);
      } else {
        rest.push_back(s);
      }
    }
    if (isPy_) {
      for (const Json& fn : fns) emitFunction(fn, jStr(jGet(fn, "id"), "name"));
      if (!fns.empty() && !rest.empty()) lines_.push_back("");
      for (const Json& s : rest) stmt(s);
      std::vector<std::string> header;
      if (needs_.math) header.push_back("import math");
      if (needs_.random) header.push_back("import random");
      if (needs_.sysexit) header.push_back("import sys");
      if (needs_.jsmod) {
        header.push_back("def __iroh_jsmod(a, b):");
        header.push_back("    return a - int(a / b) * b");
        header.push_back("");
      }
      if (needs_.jsdiv) {
        header.push_back("def __iroh_jsdiv(a, b):");
        header.push_back("    q = a / b");
        header.push_back("    if q != q:");
        header.push_back("        return q");
        header.push_back("    if -9007199254740992 <= q <= 9007199254740992:");
        header.push_back("        i = int(q)");
        header.push_back("        if i == q:");
        header.push_back("            return i");
        header.push_back("    return q");
        header.push_back("");
      }
      if (needs_.jsbool) {
        header.push_back("def __iroh_jsbool(v):");
        header.push_back("    return \"true\" if v else \"false\"");
        header.push_back("");
      }
      if (needs_.jsnum) {
        header.push_back("def __iroh_jsnum(v):");
        header.push_back("    if v != v: return \"NaN\"");
        header.push_back("    if v == float(\"inf\"): return \"Infinity\"");
        header.push_back("    if v == float(\"-inf\"): return \"-Infinity\"");
        header.push_back("    if v == 0: return \"0\"");
        header.push_back("    neg = v < 0");
        header.push_back("    if neg: v = -v");
        header.push_back("    s = repr(v)");
        header.push_back("    if \"e\" in s:");
        header.push_back("        mant, exp = s.split(\"e\")");
        header.push_back("        k = int(exp) + 1");
        header.push_back("        digits = mant.replace(\".\", \"\")");
        header.push_back("    elif \".\" in s:");
        header.push_back("        ip, fp = s.split(\".\")");
        header.push_back("        k = len(ip)");
        header.push_back("        digits = ip + fp");
        header.push_back("    else:");
        header.push_back("        k = len(s)");
        header.push_back("        digits = s");
        header.push_back("    digits = digits.rstrip(\"0\") or \"0\"");
        header.push_back("    n = len(digits)");
        header.push_back("    if 0 < k <= n <= 21:");
        header.push_back("        out = digits[:k]");
        header.push_back("        if k < n: out += \".\" + digits[k:]");
        header.push_back("    elif n < k <= 21:");
        header.push_back("        out = digits + \"0\" * (k - n)");
        header.push_back("    elif -6 < k <= 0:");
        header.push_back("        out = \"0.\" + \"0\" * (-k) + digits");
        header.push_back("    else:");
        header.push_back("        out = digits[0]");
        header.push_back("        if n > 1: out += \".\" + digits[1:]");
        header.push_back("        out += \"e\" + (\"+\" if k - 1 >= 0 else \"-\") + str(abs(k - 1))");
        header.push_back("    return (\"-\" if neg else \"\") + out");
        header.push_back("");
      }
      if (needs_.unsupportedHelper) {
        header.push_back("def _iroh_unsupported(msg):");
        header.push_back("    raise NotImplementedError(\"IrohRedux: \" + msg)");
        header.push_back("");
      }
      std::vector<std::string> all = header;
      all.insert(all.end(), lines_.begin(), lines_.end());
      return {joinLines(all, "\n") + "\n", counts_};
    }
    // C++: body first (into a temp array at indent 1), then
    // functions, then main().
    std::vector<std::string> bodyLines;
    std::swap(lines_, bodyLines);
    indentLevel_ = 1;
    for (const Json& s : rest) stmt(s);
    indentLevel_ = 0;
    std::swap(lines_, bodyLines);
    for (const Json& fn : fns) emitFunction(fn, jStr(jGet(fn, "id"), "name"));
    if (!fns.empty()) lines_.push_back("");
    lines_.push_back("int main() {");
    if (needs_.cout) lines_.push_back("  std::cout << std::boolalpha;");
    for (const std::string& l : bodyLines) lines_.push_back(l);
    lines_.push_back("  return 0;");
    lines_.push_back("}");
    std::vector<std::string> header;
    header.push_back("#include <iostream>");
    header.push_back("#include <string>");
    header.push_back("#include <vector>");
    if (needs_.cmath) header.push_back("#include <cmath>");
    if (needs_.algorithm) header.push_back("#include <algorithm>");
    if (needs_.stdexcept) header.push_back("#include <stdexcept>");
    if (needs_.cstdlib) header.push_back("#include <cstdlib>");
    if (needs_.vectorHelper) {
      header.push_back("");
      header.push_back("template <typename T>");
      header.push_back("void __iroh_print_vec(const std::vector<T>& v) {");
      header.push_back("  std::cout << \"[\";");
      header.push_back("  for (size_t i = 0; i < v.size(); ++i) {");
      header.push_back("    if (i) std::cout << \", \";");
      header.push_back("    std::cout << v[i];");
      header.push_back("  }");
      header.push_back("  std::cout << \"]\";");
      header.push_back("}");
    }
    if (needs_.jsnum) {
      header.push_back("");
      if (!needs_.cmath) header.push_back("#include <cmath>");
      header.push_back("#include <cstdio>");
      header.push_back("#include <sstream>");
      header.push_back("std::string __iroh_jsnum(double v) {");
      header.push_back("  if (std::isnan(v)) return \"NaN\";");
      header.push_back("  if (std::isinf(v)) return v > 0 ? \"Infinity\" : \"-Infinity\";");
      header.push_back("  if (v == 0) return \"0\";");
      header.push_back("  bool neg = v < 0;");
      header.push_back("  if (neg) v = -v;");
      header.push_back("  std::string digits;");
      header.push_back("  int k = 0;");
      header.push_back("  char buf[64];");
      header.push_back("  for (int p = 1; p <= 17; ++p) {");
      header.push_back("    std::snprintf(buf, sizeof(buf), \"%.*e\", p - 1, v);");
      header.push_back("    std::string s(buf);");
      header.push_back("    size_t epos = s.find('e');");
      header.push_back("    int e = std::stoi(s.substr(epos + 1));");
      header.push_back("    std::string d;");
      header.push_back("    d += s[0];");
      header.push_back("    size_t dot = s.find('.');");
      header.push_back("    if (dot != std::string::npos) {");
      header.push_back("      for (size_t j = dot + 1; j < epos; ++j) d += s[j];");
      header.push_back("    }");
      header.push_back("    while (d.size() > 1 && d[d.size() - 1] == '0') d.pop_back();");
      header.push_back("    if (std::stod(s) == v) { digits = d; k = e + 1; break; }");
      header.push_back("  }");
      header.push_back("  if (digits.empty()) { std::ostringstream os; os << v; return os.str(); }");
      header.push_back("  int n = (int)digits.size();");
      header.push_back("  std::string out = neg ? \"-\" : \"\";");
      header.push_back("  if (k > 0 && k <= n && n <= 21) {");
      header.push_back("    out += digits.substr(0, k);");
      header.push_back("    if (k < n) { out += \".\"; out += digits.substr(k); }");
      header.push_back("  } else if (n < k && k <= 21) {");
      header.push_back("    out += digits;");
      header.push_back("    for (int i = 0; i < k - n; ++i) out += \"0\";");
      header.push_back("  } else if (k > -6 && k <= 0) {");
      header.push_back("    out += \"0.\";");
      header.push_back("    for (int i = 0; i < -k; ++i) out += \"0\";");
      header.push_back("    out += digits;");
      header.push_back("  } else {");
      header.push_back("    out += digits.substr(0, 1);");
      header.push_back("    if (n > 1) { out += \".\"; out += digits.substr(1); }");
      header.push_back("    out += \"e\";");
      header.push_back("    out += (k - 1 >= 0 ? \"+\" : \"-\");");
      header.push_back("    out += std::to_string(k - 1 >= 0 ? k - 1 : -(k - 1));");
      header.push_back("  }");
      header.push_back("  return out;");
      header.push_back("}");
    }
    header.push_back("");
    std::vector<std::string> all = header;
    all.insert(all.end(), lines_.begin(), lines_.end());
    return {joinLines(all, "\n") + "\n", counts_};
  }

 private:
  std::string indentStr() const {
    std::string out;
    long n = indentLevel_ * (isPy_ ? 4 : 2);
    for (long i = 0; i < n; ++i) out += " ";
    return out;
  }
  void emitLine(const std::string& text) {
    lines_.push_back(indentStr() + text);
  }
  void noteOnce(const std::string& key, const std::string& text) {
    if (!noted_.count(key)) {
      noted_.insert(key);
      report_.notes.push_back(text);
    }
  }
  void markUnsupported(const std::string& construct,
                       const std::string& message) {
    report_.ok = false;
    report_.unsupported.push_back({construct, message});
  }
  void recordAssumption(const std::string& what, const std::string& evidence) {
    report_.assumptions.push_back({what, evidence});
  }
  std::string stubExpr(const std::string& detail) {
    if (isPy_) {
      needs_.unsupportedHelper = true;
      return "_iroh_unsupported(" + jsQuoted(detail) + ")";
    }
    needs_.stdexcept = true;
    return "(throw std::runtime_error(" + jsQuoted("IrohRedux: " + detail) + "))";
  }
  std::string stubStmt(const std::string& detail) {
    if (isPy_) {
      return "raise NotImplementedError(" + jsQuoted("IrohRedux: " + detail) + ")";
    }
    needs_.stdexcept = true;
    return "throw std::runtime_error(" + jsQuoted("IrohRedux: " + detail) + ");";
  }
  std::string unsupportedExpr(const std::string& detail,
                              const std::string& construct) {
    markUnsupported(construct, detail);
    return stubExpr(detail);
  }
  void unsupportedStmt(const std::string& detail,
                       const std::string& construct) {
    markUnsupported(construct, detail);
    emitLine(stubStmt(detail));
  }
  std::string paren(const std::string& exprStr, const Json& childNode,
                    long parentPrec) {
    if (precedenceOf(childNode) < parentPrec) return "(" + exprStr + ")";
    return exprStr;
  }

  std::string literalValue(const Json& node) {
    if (jHas(node, "regex") && !jGet(node, "regex").is_null()) {
      return unsupportedExpr("regular expression literal", "Literal");
    }
    const Json& v = jGet(node, "value");
    if (v.is_null()) {
      if (isPy_) return "None";
      return unsupportedExpr("null literal has no C++ equivalent in v1",
                             "Literal");
    }
    if (v.is_number()) {
      double d = v.as_number();
      if (std::isnan(d)) {
        if (!isPy_) needs_.cmath = true;
        return isPy_ ? "float('nan')" : "NAN";
      }
      if (std::isinf(d)) {
        if (!isPy_) needs_.cmath = true;
        return isPy_ ? (d > 0 ? "float('inf')" : "float('-inf')")
                     : (d > 0 ? "INFINITY" : "-INFINITY");
      }
      return jsNumToString(d);
    }
    if (v.is_string()) return jsJsonStringify(v);
    if (v.is_bool()) {
      return isPy_ ? (v.as_bool() ? "True" : "False")
                   : (v.as_bool() ? "true" : "false");
    }
    return unsupportedExpr("literal of unsupported type", "Literal");
  }

  std::optional<std::string> pyLogicalType(const Json& node) {
    if (jType(node) != "LogicalExpression") return inferType(node, ctx_);
    std::optional<std::string> lt = pyLogicalType(jGet(node, "left"));
    std::optional<std::string> rt = pyLogicalType(jGet(node, "right"));
    if (lt && rt && *lt == *rt) return lt;
    return std::nullopt;
  }

  std::string pyStringOf(const Json& node) {
    std::optional<std::string> t = inferType(node, ctx_);
    if (jType(node) == "LogicalExpression") t = pyLogicalType(node);
    std::string s = expr(node, 16);
    if (t && *t == "std::string") return s;
    if (t && *t == "int") return "str(" + s + ")";
    if (t && *t == "bool") return "(\"true\" if " + s + " else \"false\")";
    if (t && *t == "double") {
      needs_.jsnum = true;
      return "__iroh_jsnum(" + s + ")";
    }
    if (t && startsWith(*t, "std::vector<")) {
      return unsupportedExpr(
          "string concatenation of an array in Python (JS joins with "
          "commas; Python str() prints brackets)",
          "BinaryExpression");
    }
    if (jType(node) == "LogicalExpression") {
      return "str(" + s + ")";
    }
    recordAssumption("string concatenation operand assumed to be a string",
                     "No static or trace type for the operand; emitted as-is");
    return s;
  }

  std::string cppStringOf(const Json& node) {
    std::optional<std::string> t = inferType(node, ctx_);
    std::string s = expr(node, 16);
    if (t && *t == "std::string") {
      const Json& v = jGet(node, "value");
      if (jType(node) == "Literal" && v.is_string()) {
        return "std::string(" + s + ")";
      }
      return s;
    }
    if (t && *t == "int") return "std::to_string(" + s + ")";
    if (t && *t == "bool") {
      return "std::string(((" + s + ") ? \"true\" : \"false\"))";
    }
    if (t && *t == "double") {
      needs_.jsnum = true;
      return "__iroh_jsnum(" + s + ")";
    }
    recordAssumption(
        "string concatenation operand assumed to be a string",
        "No static or trace type for the operand; emitted as std::string(...)");
    return "std::string(" + s + ")";
  }

  std::string templateLiteral(const Json& node) {
    const std::vector<Json>& quasis = jArr(node, "quasis");
    const std::vector<Json>& exprs = jArr(node, "expressions");
    std::vector<std::string> parts;
    for (size_t ii = 0; ii < quasis.size(); ++ii) {
      const Json& q = quasis[ii];
      const Json& val = jGet(q, "value");
      const Json& cooked = jGet(val, "cooked");
      std::string raw = !cooked.is_null() ? cooked.as_string()
                                          : jStr(val, "raw");
      if (isPy_) {
        if (!raw.empty()) parts.push_back(jsQuoted(raw));
      } else {
        if (!raw.empty()) parts.push_back("std::string(" + jsQuoted(raw) + ")");
      }
      if (ii < exprs.size()) {
        const Json& e = exprs[ii];
        std::optional<std::string> t = inferType(e, ctx_);
        if (isPy_) {
          if (jType(e) == "LogicalExpression") t = pyLogicalType(e);
          if (t && *t == "std::string") {
            parts.push_back(expr(e, 16));
          } else if (t && *t == "int") {
            parts.push_back("str(" + expr(e, 16) + ")");
          } else if (t && *t == "bool") {
            needs_.jsbool = true;
            parts.push_back("__iroh_jsbool(" + expr(e, 16) + ")");
          } else if (t && *t == "double") {
            needs_.jsnum = true;
            parts.push_back("__iroh_jsnum(" + expr(e, 16) + ")");
          } else if (t && startsWith(*t, "std::vector<")) {
            return unsupportedExpr(
                "template literal interpolation of an array in Python (JS "
                "joins with commas; Python str() prints brackets)",
                "TemplateLiteral");
          } else {
            recordAssumption("template literal interpolation coerced with str()",
                             "No static or trace type for the interpolation");
            parts.push_back("str(" + expr(e, 16) + ")");
          }
        } else {
          if (t && *t == "std::string") {
            parts.push_back(expr(e, 16));
          } else if (t && *t == "int") {
            parts.push_back("std::to_string(" + expr(e, 16) + ")");
          } else if (t && *t == "bool") {
            parts.push_back("((" + expr(e, 16) + ") ? \"true\" : \"false\")");
          } else if (t && *t == "double") {
            needs_.jsnum = true;
            parts.push_back("__iroh_jsnum(" + expr(e, 16) + ")");
          } else {
            return unsupportedExpr(
                "template literal interpolation of non-string, non-integer, "
                "non-double value in C++",
                "TemplateLiteral");
          }
        }
      }
    }
    if (isPy_) {
      return "(" + (parts.empty() ? std::string("\"\"")
                                  : joinLines(parts, " + ")) +
             ")";
    }
    if (parts.empty()) return "std::string(\"\")";
    return joinLines(parts, " + ");
  }

  std::string memberExpr(const Json& node) {
    std::string obj = expr(jGet(node, "object"), 15);
    if (!jGet(node, "computed").as_bool()) {
      const Json& propNode = jGet(node, "property");
      std::string prop = jHas(propNode, "name") ? jStr(propNode, "name")
                                                : jsValueToJsString(jGet(propNode, "value"));
      if (prop == "length") {
        if (isPy_) return "len(" + obj + ")";
        return obj + ".size()";
      }
      return obj + "." + prop;
    }
    return obj + "[" + expr(jGet(node, "property"), 16) + "]";
  }

  // JS String(value) for a member property value (a Literal string
  // in practice).
  static std::string jsValueToJsString(const Json& v) {
    if (v.is_string()) return v.as_string();
    if (v.is_number()) return jsNumToString(v.as_number());
    if (v.is_bool()) return v.as_bool() ? "true" : "false";
    return "";
  }

  std::string callExpr(const Json& node) {
    const Json& callee = jGet(node, "callee");
    const std::vector<Json>& args = jArr(node, "arguments");
    // console.log(...)
    if (jType(callee) == "MemberExpression" &&
        !jGet(callee, "computed").as_bool() &&
        jType(jGet(callee, "object")) == "Identifier" &&
        jStr(jGet(callee, "object"), "name") == "console" &&
        jStr(jGet(callee, "property"), "name") == "log") {
      counts_.outputs += 1;
      if (isPy_) {
        std::vector<std::string> parts;
        for (const Json& a : args) {
          if (jType(a) == "SpreadElement") {
            return unsupportedExpr("spread arguments to console.log",
                                   "CallExpression");
          }
          const Json& av = jGet(a, "value");
          if (jType(a) == "Literal" && av.is_null()) {
            parts.push_back("\"null\"");
          } else if (jType(a) == "Literal" && av.is_bool()) {
            parts.push_back(av.as_bool() ? "\"true\"" : "\"false\"");
          } else if ((jType(a) == "LogicalExpression"
                          ? pyLogicalType(a)
                          : inferType(a, ctx_)) ==
                     std::optional<std::string>("bool")) {
            parts.push_back("(\"true\" if " + expr(a, 16) + " else \"false\")");
          } else if (inferType(a, ctx_) ==
                     std::optional<std::string>("double")) {
            needs_.jsnum = true;
            parts.push_back("__iroh_jsnum(" + expr(a, 16) + ")");
          } else {
            parts.push_back(expr(a, 16));
          }
        }
        return "print(" + joinLines(parts, ", ") + ")";
      }
      return unsupportedExpr(
          "console.log used as an expression (C++ emits it as statements)",
          "CallExpression");
    }
    // Math.*
    if (jType(callee) == "MemberExpression" &&
        !jGet(callee, "computed").as_bool() &&
        jType(jGet(callee, "object")) == "Identifier" &&
        jStr(jGet(callee, "object"), "name") == "Math") {
      std::string prop = jStr(jGet(callee, "property"), "name");
      static const std::set<std::string> kMathFns = {
          "floor", "ceil", "round", "trunc", "sqrt",
          "abs",   "pow",  "max",   "min"};
      if (prop == "random") {
        return unsupportedExpr(
            "Math.random() has no deterministic equivalent in v1",
            "CallExpression");
      }
      if (!kMathFns.count(prop)) {
        return unsupportedExpr("Math." + prop + " is not in the v1 scope",
                               "CallExpression");
      }
      std::vector<std::string> argStrs;
      for (const Json& a : args) argStrs.push_back(expr(a, 16));
      std::string joined = joinLines(argStrs, ", ");
      if (isPy_) {
        if (prop == "max" || prop == "min" || prop == "abs") {
          return prop + "(" + joined + ")";
        }
        if (prop == "pow") {
          if (args.size() != 2) {
            return unsupportedExpr(
                "Math.pow with " + std::to_string(args.size()) +
                    " argument(s) (v1 supports exactly 2)",
                "CallExpression");
          }
          return "(" + expr(args[0], 16) + " ** " + expr(args[1], 16) + ")";
        }
        if (prop == "round") {
          if (args.size() != 1) {
            return unsupportedExpr(
                "Math.round with " + std::to_string(args.size()) +
                    " argument(s) (v1 supports exactly 1)",
                "CallExpression");
          }
          needs_.math = true;
          noteOnce("math-round",
                   "Math.round is emulated as math.floor(x + 0.5) — Python's "
                   "round() is banker's rounding, JS rounds half up.");
          return "math.floor(" + joined + " + 0.5)";
        }
        needs_.math = true;
        return "math." + prop + "(" + joined + ")";
      }
      needs_.cmath = true;
      if (prop == "max" || prop == "min") needs_.algorithm = true;
      return "std::" + prop + "(" + joined + ")";
    }
    if (jType(callee) == "Identifier") {
      std::string name = jStr(callee, "name");
      if (name == "parseInt") {
        if (isPy_) return "int(" + expr(args[0], 16) + ")";
        return "std::stoi(" + expr(args[0], 16) + ")";
      }
      if (name == "parseFloat") {
        if (isPy_) return "float(" + expr(args[0], 16) + ")";
        return "std::stod(" + expr(args[0], 16) + ")";
      }
      if (name == "String") {
        if (isPy_) {
          std::optional<std::string> at = inferType(args[0], ctx_);
          if (at && *at == "double") {
            needs_.jsnum = true;
            return "__iroh_jsnum(" + expr(args[0], 16) + ")";
          }
          if (at && *at == "bool") {
            return "(\"true\" if " + expr(args[0], 16) + " else \"false\")";
          }
          if (at && startsWith(*at, "std::vector<")) {
            return unsupportedExpr(
                "String() of an array in Python (JS joins with commas; "
                "Python str() prints brackets)",
                "CallExpression");
          }
          return "str(" + expr(args[0], 16) + ")";
        }
        if (inferType(args[0], ctx_) == std::optional<std::string>("double")) {
          needs_.jsnum = true;
          return "__iroh_jsnum(" + expr(args[0], 16) + ")";
        }
        if (inferType(args[0], ctx_) == std::optional<std::string>("bool")) {
          return "std::string(((" + expr(args[0], 16) +
                 ") ? \"true\" : \"false\"))";
        }
        return "std::to_string(" + expr(args[0], 16) + ")";
      }
      if (name == "Number") {
        if (isPy_) return "float(" + expr(args[0], 16) + ")";
        return "std::stod(" + expr(args[0], 16) + ")";
      }
      if (name == "Boolean") {
        if (isPy_) return "bool(" + expr(args[0], 16) + ")";
        return unsupportedExpr("Boolean() has no direct C++ equivalent in v1",
                               "CallExpression");
      }
      std::vector<std::string> parts;
      for (const Json& a : args) {
        if (jType(a) == "SpreadElement") {
          return unsupportedExpr("spread arguments", "CallExpression");
        }
        parts.push_back(expr(a, 16));
      }
      return name + "(" + joinLines(parts, ", ") + ")";
    }
    if (jType(callee) == "MemberExpression") {
      const Json& propNode = jGet(callee, "property");
      bool computed = jGet(callee, "computed").as_bool();
      // JS: prop is null for a computed callee, and the unsupported
      // message stringifies it as "null".
      std::string prop =
          computed ? "null" : (jHas(propNode, "name")
                                   ? jStr(propNode, "name")
                                   : jsValueToJsString(jGet(propNode, "value")));
      const Json& objNode = jGet(callee, "object");
      if (jType(objNode) == "Identifier" && jStr(objNode, "name") == "process" &&
          prop == "exit") {
        std::string code = args.empty() ? "0" : expr(args[0], 16);
        if (isPy_) {
          needs_.sysexit = true;
          return "sys.exit(" + code + ")";
        }
        needs_.cstdlib = true;
        return "std::exit(" + code + ")";
      }
      std::string obj = expr(objNode, 15);
      if (prop == "push") {
        std::vector<std::string> parts;
        for (const Json& a : args) parts.push_back(expr(a, 16));
        if (isPy_) return obj + ".append(" + joinLines(parts, ", ") + ")";
        return obj + ".push_back(" + joinLines(parts, ", ") + ")";
      }
      if (prop == "toUpperCase") {
        if (isPy_) return obj + ".upper()";
        return unsupportedExpr(
            "String.toUpperCase() has no stdlib one-liner in C++ v1",
            "CallExpression");
      }
      if (prop == "toLowerCase") {
        if (isPy_) return obj + ".lower()";
        return unsupportedExpr(
            "String.toLowerCase() has no stdlib one-liner in C++ v1",
            "CallExpression");
      }
      return unsupportedExpr("method call ." + prop + " is not in the v1 scope",
                             "CallExpression");
    }
    return unsupportedExpr("call of computed or unusual callee",
                           "CallExpression");
  }

  std::string binaryExpr(const Json& node) {
    std::string op = jStr(node, "operator");
    const Json& left = jGet(node, "left");
    const Json& right = jGet(node, "right");
    if (op == "instanceof" || op == "in") {
      return unsupportedExpr("operator " + op + " is not in the v1 scope",
                             "BinaryExpression");
    }
    if (op == "**") {
      if (isPy_) {
        return paren(expr(left, 13), left, 13) + " ** " +
               paren(expr(right, 13), right, 13);
      }
      needs_.cmath = true;
      return "std::pow(" + expr(left, 16) + ", " + expr(right, 16) + ")";
    }
    if (op == "%") {
      if (isPy_) {
        needs_.jsmod = true;
        return "__iroh_jsmod(" + expr(left, 16) + ", " + expr(right, 16) + ")";
      }
      std::optional<std::string> lt = inferType(left, ctx_);
      std::optional<std::string> rt = inferType(right, ctx_);
      if ((lt && *lt == "double") || (rt && *rt == "double")) {
        needs_.cmath = true;
        return "std::fmod(" + expr(left, 16) + ", " + expr(right, 16) + ")";
      }
    }
    if (op == "/" && isPy_) {
      needs_.jsdiv = true;
      return "__iroh_jsdiv(" + expr(left, 16) + ", " + expr(right, 16) + ")";
    }
    std::string outOp = op;
    if (op == "===") outOp = "==";
    else if (op == "!==") outOp = "!=";
    else if (op == "&&") outOp = isPy_ ? "and" : "&&";
    else if (op == "||") outOp = isPy_ ? "or" : "||";
    long myPrec = precedenceOf(node);
    if (op == "+") {
      std::optional<std::string> lt = inferType(left, ctx_);
      std::optional<std::string> rt = inferType(right, ctx_);
      bool leftIsStr = (lt && *lt == "std::string") ||
                       (jType(left) == "Literal" &&
                        jGet(left, "value").is_string());
      bool rightIsStr = (rt && *rt == "std::string") ||
                        (jType(right) == "Literal" &&
                         jGet(right, "value").is_string());
      if (leftIsStr || rightIsStr) {
        if (isPy_) return pyStringOf(left) + " + " + pyStringOf(right);
        return cppStringOf(left) + " + " + cppStringOf(right);
      }
    }
    return paren(expr(left, myPrec), left, myPrec) + " " + outOp + " " +
           paren(expr(right, myPrec), right, myPrec);
  }

  std::string expr(const Json& node, long parentPrec) {
    std::string t = jType(node);
    if (t.empty()) return unsupportedExpr("missing expression", "Expression");
    if (t == "Literal") return literalValue(node);
    if (t == "Identifier") {
      std::string name = jStr(node, "name");
      if (name == "undefined") {
        return unsupportedExpr("undefined has no equivalent in v1",
                               "Identifier");
      }
      return name;
    }
    if (t == "ArrayExpression") {
      const std::vector<Json>& els = jArr(node, "elements");
      if (els.empty()) {
        if (!isPy_) {
          return unsupportedExpr(
              "empty array literal needs an element type in C++ (give a "
              "trace or a type hint)",
              "ArrayExpression");
        }
        return "[]";
      }
      std::vector<std::string> parts;
      for (const Json& el : els) {
        if (el.is_null()) {
          parts.push_back(isPy_ ? "None"
                                : unsupportedExpr("hole in array literal",
                                                  "ArrayExpression"));
        } else if (jType(el) == "SpreadElement") {
          return unsupportedExpr("spread in array literal", "ArrayExpression");
        } else {
          parts.push_back(expr(el, 16));
        }
      }
      if (isPy_) return "[" + joinLines(parts, ", ") + "]";
      std::optional<std::string> elemType = inferType(els[0], ctx_);
      if (!elemType) {
        return unsupportedExpr(
            "array literal element type could not be determined in C++",
            "ArrayExpression");
      }
      return "std::vector<" + *elemType + ">{" + joinLines(parts, ", ") + "}";
    }
    if (t == "MemberExpression") return memberExpr(node);
    if (t == "CallExpression") return callExpr(node);
    if (t == "BinaryExpression" || t == "LogicalExpression") {
      return binaryExpr(node);
    }
    if (t == "UnaryExpression") {
      std::string op = jStr(node, "operator");
      if (op == "typeof" || op == "void" || op == "delete") {
        return unsupportedExpr("unary operator " + op +
                                   " is not in the v1 scope",
                               "UnaryExpression");
      }
      std::string outOp = (op == "!" && isPy_) ? "not " : op;
      std::string arg = expr(jGet(node, "argument"), 14);
      if (precedenceOf(jGet(node, "argument")) < 14) arg = "(" + arg + ")";
      return outOp + arg;
    }
    if (t == "UpdateExpression") {
      if (isPy_) {
        return unsupportedExpr(
            "++ / -- as an expression (Python has no increment operator; "
            "use it as a statement)",
            "UpdateExpression");
      }
      std::string arg = expr(jGet(node, "argument"), 16);
      std::string op = jStr(node, "operator");
      return jGet(node, "prefix").as_bool() ? op + arg : arg + op;
    }
    if (t == "AssignmentExpression") {
      std::string op = jStr(node, "operator");
      if (op == "**=" && !isPy_) {
        return unsupportedExpr("**= has no C++ equivalent in v1",
                               "AssignmentExpression");
      }
      if ((op == "||=" || op == "&&=" || op == "?" "?=") && isPy_) {
        return unsupportedExpr("logical assignment " + op +
                                   " has no Python equivalent",
                               "AssignmentExpression");
      }
      if (op == "||=" || op == "&&=" || op == "?" "?=") {
        return unsupportedExpr("logical assignment " + op +
                                   " has no C++ equivalent",
                               "AssignmentExpression");
      }
      return expr(jGet(node, "left"), 1) + " " + op + " " +
             expr(jGet(node, "right"), 1);
    }
    if (t == "ConditionalExpression") {
      if (isPy_) {
        return expr(jGet(node, "consequent"), 2) + " if " +
               expr(jGet(node, "test"), 2) + " else " +
               expr(jGet(node, "alternate"), 2);
      }
      return expr(jGet(node, "test"), 2) + " ? " +
             expr(jGet(node, "consequent"), 2) + " : " +
             expr(jGet(node, "alternate"), 2);
    }
    if (t == "TemplateLiteral") return templateLiteral(node);
    if (t == "SequenceExpression") {
      if (isPy_) {
        return unsupportedExpr(
            "comma (sequence) expressions have no Python equivalent",
            "SequenceExpression");
      }
      std::vector<std::string> parts;
      for (const Json& e : jArr(node, "expressions")) {
        parts.push_back(expr(e, 16));
      }
      return "(" + joinLines(parts, ", ") + ")";
    }
    if (t == "ArrowFunctionExpression" || t == "FunctionExpression") {
      return unsupportedExpr(
          "function value in expression position (v1 translates functions "
          "declared as statements only)",
          t);
    }
    if (t == "AwaitExpression" || t == "YieldExpression" ||
        t == "NewExpression" || t == "ObjectExpression" ||
        t == "ClassExpression" || t == "TaggedTemplateExpression") {
      return unsupportedExpr(t + " is not in the v1 scope", t);
    }
    (void)parentPrec;
    return unsupportedExpr("expression " + t + " is not in the v1 scope", t);
  }

  std::vector<std::string> paramList(const std::vector<Json>& params) {
    std::vector<std::string> out;
    for (const Json& p : params) {
      std::string t = jType(p);
      if (t == "Identifier") {
        out.push_back(jStr(p, "name"));
      } else if (t == "AssignmentPattern") {
        out.push_back(jStr(jGet(p, "left"), "name") + " = " +
                      expr(jGet(p, "right"), 16));
      } else if (t == "RestElement") {
        out.push_back(
            unsupportedExpr("rest parameters are not in the v1 scope",
                            "RestElement"));
      } else {
        out.push_back(unsupportedExpr(
            "parameter pattern is not in the v1 scope", t));
      }
    }
    return out;
  }

  struct CppSig {
    std::vector<std::string> params;
    std::string ret;
  };

  static void collectReturns(const Json& n, std::vector<const Json*>& out) {
    if (n.is_array()) {
      for (const Json& e : n.as_array()) collectReturns(e, out);
      return;
    }
    if (!n.is_object()) return;
    std::string t = jType(n);
    if (t == "FunctionDeclaration" || t == "FunctionExpression" ||
        t == "ArrowFunctionExpression") {
      return;  // do not descend into nested functions
    }
    if (t == "ReturnStatement" && jHas(n, "argument") &&
        !jGet(n, "argument").is_null()) {
      out.push_back(&jGet(n, "argument"));
    }
    for (const auto& kv : n.as_object()) collectReturns(kv.second, out);
  }

  // C++ signature for a function; nullopt when untypeable (the
  // unsupported entries are recorded on the way).
  std::optional<CppSig> cppSignature(const Json& fnNode,
                                     const std::string& fnName) {
    CppSig sig;
    const FuncCtx* traceFn = nullptr;
    auto fit = ctx_.funcs.find(fnName);
    if (fit != ctx_.funcs.end()) traceFn = &fit->second;
    bool paramsFromTrace = false;
    const std::vector<Json>& params = jArr(fnNode, "params");
    for (size_t ii = 0; ii < params.size(); ++ii) {
      const Json& p = params[ii];
      std::string pname = jType(p) == "Identifier"
                              ? jStr(p, "name")
                              : (jHas(jGet(p, "left"), "name")
                                     ? jStr(jGet(p, "left"), "name")
                                     : "?");
      std::string def = jType(p) == "AssignmentPattern"
                            ? " = " + expr(jGet(p, "right"), 16)
                            : "";
      std::optional<std::string> t;
      if (traceFn && traceFn->hasParams && ii < traceFn->params.size() &&
          traceFn->params[ii]) {
        t = traceFn->params[ii];
        if (traceFn->paramsFrom == "trace") paramsFromTrace = true;
      }
      if (!t && hints_ && hasFuncHint(fnName)) {
        const FuncHint& h = hints_->functions.at(fnName);
        if (h.hasParams && ii < h.params.size()) t = h.params[ii];
      }
      if (!t) {
        markUnsupported(
            "FunctionDeclaration",
            "C++ parameter '" + pname + "' of '" + fnName +
                "' has no type: the function was never called in the "
                "trace and no type hint was given (pass types in "
                "options.types)");
        return std::nullopt;
      }
      if (traceFn && traceFn->paramsFrom == "trace") {
        bool refused = false;
        for (const ParamConflict& c : traceFn->paramsConflict) {
          if (c.index == static_cast<long>(ii)) {
            markUnsupported(
                "FunctionDeclaration",
                "C++ parameter '" + pname + "' of '" + fnName +
                    "' was called with conflicting types (" + c.first +
                    " in the first call, " + c.other + " in call " +
                    std::to_string(c.call + 1) +
                    ") — one C++ signature cannot cover both; split the "
                    "function into one per argument type (a type hint "
                    "cannot override trace evidence)");
            refused = true;
            break;
          }
        }
        if (refused) return std::nullopt;
      }
      sig.params.push_back(*t + " " + pname + def);
    }
    if (paramsFromTrace) {
      long callCount = traceFn ? (traceFn->callCount ? traceFn->callCount : 1) : 1;
      recordAssumption(
          "parameter types of '" + fnName + "' (" +
              joinLines(sig.params, ", ") +
              ") taken from the trace (verified consistent across " +
              std::to_string(callCount) + " call" +
              (callCount == 1 ? "" : "s") + ")",
          "FUNCTION_CALL '" + fnName + "' arguments " +
              (traceFn && traceFn->hasArgs ? jsJsonStringify(traceFn->args)
                                            : std::string("[]")));
    }
    std::optional<std::string> ret;
    bool retFromTrace = false;
    if (hints_ && hasFuncHint(fnName) &&
        hints_->functions.at(fnName).hasReturns) {
      ret = hints_->functions.at(fnName).returns;
    }
    if (!ret) {
      std::vector<const Json*> rets;
      collectReturns(jGet(fnNode, "body"), rets);
      if (rets.empty()) {
        ret = "void";
      } else {
        std::vector<std::optional<std::string>> types;
        for (const Json* r : rets) types.push_back(inferType(*r, ctx_));
        std::optional<std::string> first = types[0];
        bool allSame = first.has_value();
        for (size_t ii = 1; ii < types.size(); ++ii) {
          if (types[ii] != first) allSame = false;
        }
        if (allSame) {
          ret = first;
        } else if (traceFn && traceFn->returns) {
          if (traceFn->hasReturnsConflict) {
            markUnsupported(
                "FunctionDeclaration",
                "C++ return type of '" + fnName +
                    "' differs across calls (" + traceFn->rcFirst +
                    " in the first call, " + traceFn->rcOther + " in call " +
                    std::to_string(traceFn->rcCall + 1) +
                    ") — one C++ signature cannot cover both; split the "
                    "function into one per argument type (a type hint "
                    "cannot override trace evidence)");
            return std::nullopt;
          }
          ret = traceFn->returns;
          if (traceFn->returnsFrom == "trace") retFromTrace = true;
        }
      }
    }
    if (retFromTrace) {
      long returnCount =
          traceFn ? (traceFn->returnCount ? traceFn->returnCount : 1) : 1;
      recordAssumption(
          "return type of '" + fnName + "' (" + *ret +
              ") taken from the trace (verified consistent across " +
              std::to_string(returnCount) + " return" +
              (returnCount == 1 ? "" : "s") + ")",
          "FUNCTION_RETURN '" + fnName + "' value " +
              (traceFn && traceFn->hasReturnValue
                   ? jsJsonStringify(traceFn->returnValue)
                   : std::string("null")));
    }
    if (!ret) {
      markUnsupported("FunctionDeclaration",
                      "C++ return type of '" + fnName +
                          "' could not be determined from the return "
                          "values, the trace, or a type hint");
      return std::nullopt;
    }
    sig.ret = *ret;
    return sig;
  }

  bool hasFuncHint(const std::string& name) const {
    return hints_ && hints_->functions.count(name) > 0;
  }

  void emitBody(const Json& block) {
    const std::vector<Json>& body = jArr(block, "body");
    if (body.empty()) {
      if (isPy_) emitLine("pass");
      return;
    }
    indentLevel_ += 1;
    for (const Json& s : body) stmt(s);
    indentLevel_ -= 1;
  }

  // emitBody for a consequent/alternate that may be a single
  // statement instead of a block (JS wraps it in a fake block).
  void emitBodyLike(const Json& node) {
    if (jType(node) == "BlockStatement") {
      emitBody(node);
      return;
    }
    indentLevel_ += 1;
    stmt(node);
    indentLevel_ -= 1;
  }

  void emitFunction(const Json& fnNode, const std::string& fnName) {
    counts_.functions += 1;
    if (isPy_) {
      std::vector<std::string> params = paramList(jArr(fnNode, "params"));
      emitLine("def " + fnName + "(" + joinLines(params, ", ") + "):");
      emitBody(jGet(fnNode, "body"));
      return;
    }
    std::optional<CppSig> sig = cppSignature(fnNode, fnName);
    if (!sig) {
      emitLine("auto " + fnName + " = " +
               stubExpr("function '" + fnName +
                        "' could not be typed for C++") +
               ";");
      return;
    }
    emitLine(sig->ret + " " + fnName + "(" + joinLines(sig->params, ", ") +
             ") {");
    emitBody(jGet(fnNode, "body"));
    emitLine("}");
  }

  struct ForPat {
    std::string name;
    Json start;
    std::string op;
    Json end;
    double step;
  };

  std::optional<ForPat> forLoopPattern(const Json& node) {
    ForPat pat;
    const Json& init = jGet(node, "init");
    if (jType(init) == "VariableDeclaration") {
      const std::vector<Json>& decls = jArr(init, "declarations");
      if (decls.size() != 1) return std::nullopt;
      const Json& d = decls[0];
      if (jType(jGet(d, "id")) != "Identifier" ||
          jGet(d, "init").is_null()) {
        return std::nullopt;
      }
      pat.name = jStr(jGet(d, "id"), "name");
      pat.start = jGet(d, "init");
    } else if (jType(init) == "AssignmentExpression" &&
               jStr(init, "operator") == "=" &&
               jType(jGet(init, "left")) == "Identifier") {
      pat.name = jStr(jGet(init, "left"), "name");
      pat.start = jGet(init, "right");
    } else {
      return std::nullopt;
    }
    const Json& test = jGet(node, "test");
    if (jType(test) != "BinaryExpression") return std::nullopt;
    if (jType(jGet(test, "left")) != "Identifier" ||
        jStr(jGet(test, "left"), "name") != pat.name) {
      return std::nullopt;
    }
    std::string op = jStr(test, "operator");
    if (op != "<" && op != "<=" && op != ">" && op != ">=") {
      return std::nullopt;
    }
    pat.op = op;
    pat.end = jGet(test, "right");
    const Json& upd = jGet(node, "update");
    if (upd.is_null()) return std::nullopt;
    if (jType(upd) == "UpdateExpression" &&
        jType(jGet(upd, "argument")) == "Identifier" &&
        jStr(jGet(upd, "argument"), "name") == pat.name) {
      pat.step = jStr(upd, "operator") == "++" ? 1 : -1;
    } else if (jType(upd) == "AssignmentExpression" &&
               jType(jGet(upd, "left")) == "Identifier" &&
               jStr(jGet(upd, "left"), "name") == pat.name) {
      std::string uop = jStr(upd, "operator");
      const Json& rv = jGet(jGet(upd, "right"), "value");
      if (uop == "+=" && jType(jGet(upd, "right")) == "Literal" &&
          rv.is_number()) {
        pat.step = rv.as_number();
      } else if (uop == "-=" && jType(jGet(upd, "right")) == "Literal" &&
                 rv.is_number()) {
        pat.step = -rv.as_number();
      } else {
        return std::nullopt;
      }
    } else {
      return std::nullopt;
    }
    return pat;
  }

  void stmt(const Json& node) {
    std::string t = jType(node);
    if (t.empty()) return;
    if (t == "BlockStatement") {
      if (isPy_) {
        for (const Json& s : jArr(node, "body")) stmt(s);
      } else {
        emitLine("{");
        indentLevel_ += 1;
        for (const Json& s : jArr(node, "body")) stmt(s);
        indentLevel_ -= 1;
        emitLine("}");
      }
      return;
    }
    if (t == "VariableDeclaration") {
      std::string kind = jStr(node, "kind");
      for (const Json& d : jArr(node, "declarations")) {
        counts_.variables += 1;
        const Json& id = jGet(d, "id");
        if (jType(id) != "Identifier") {
          unsupportedStmt("destructuring declaration is not in the v1 scope",
                          "VariableDeclaration");
          continue;
        }
        std::string name = jStr(id, "name");
        const Json& init = jGet(d, "init");
        if (!init.is_null() && jType(init) == "ArrowFunctionExpression") {
          // Emit as a function: synthesize a FunctionDeclaration-
          // shaped node (an expression body becomes a return).
          Json fn;
          fn.value = Json::Object{{"type", mkJsonString("FunctionDeclaration")},
                                  {"id", id},
                                  {"params", jGet(init, "params")},
                                  {"body", jGet(init, "body")}};
          if (jType(jGet(init, "body")) != "BlockStatement") {
            Json ret;
            ret.value = Json::Object{{"type", mkJsonString("ReturnStatement")},
                                     {"argument", jGet(init, "body")}};
            Json blk;
            blk.value = Json::Object{{"type", mkJsonString("BlockStatement")},
                                     {"body", mkJsonArray({ret})}};
            // rebuild fn with the wrapped body
            fn.value = Json::Object{{"type", mkJsonString("FunctionDeclaration")},
                                    {"id", id},
                                    {"params", jGet(init, "params")},
                                    {"body", blk}};
          }
          emitFunction(fn, name);
          continue;
        }
        if (isPy_) {
          emitLine(name + " = " +
                   (init.is_null() ? std::string("None") : expr(init, 16)));
        } else if (init.is_null()) {
          auto vit = ctx_.vars.find(name);
          if (vit == ctx_.vars.end()) {
            markUnsupported(
                "VariableDeclaration",
                "C++ variable '" + name +
                    "' declared without an initializer and no type "
                    "evidence (no later assignment in the trace, no "
                    "type hint)");
            emitLine(stubStmt("variable '" + name +
                              "' could not be typed for C++"));
          } else {
            emitLine(vit->second + " " + name + ";");
          }
        } else if (jType(init) == "ArrayExpression") {
          const std::vector<Json>& els = jArr(init, "elements");
          std::optional<std::string> elemType;
          if (!els.empty()) elemType = inferType(els[0], ctx_);
          if (!elemType) {
            auto vit = ctx_.vars.find(name);
            if (vit != ctx_.vars.end()) {
              const std::string& vt = vit->second;
              if (startsWith(vt, "std::vector<") && !vt.empty() &&
                  vt.back() == '>') {
                elemType = vt.substr(13, vt.size() - 14);
              }
            }
          }
          if (!elemType) {
            markUnsupported("VariableDeclaration",
                            "C++ array '" + name +
                                "' element type could not be determined");
            emitLine(stubStmt("array '" + name +
                              "' could not be typed for C++"));
          } else {
            std::vector<std::string> parts;
            for (const Json& el : els) parts.push_back(expr(el, 16));
            emitLine("std::vector<" + *elemType + "> " + name + " = {" +
                     joinLines(parts, ", ") + "};");
          }
        } else {
          std::optional<std::string> tt = inferType(init, ctx_);
          if (tt) ctx_.vars[name] = *tt;
          std::string kindPrefix;
          if (tt && *tt == "std::string") {
            kindPrefix = kind == "const" ? "const std::string " : "std::string ";
          } else if (tt && startsWith(*tt, "std::vector<")) {
            kindPrefix = *tt + " ";
          } else {
            kindPrefix = kind == "const" ? "const auto " : "auto ";
          }
          emitLine(kindPrefix + name + " = " + expr(init, 16) + ";");
        }
      }
      return;
    }
    if (t == "FunctionDeclaration") {
      emitFunction(node, jStr(jGet(node, "id"), "name"));
      return;
    }
    if (t == "ReturnStatement") {
      const Json& arg = jGet(node, "argument");
      if (isPy_) {
        emitLine(arg.is_null() ? "return" : "return " + expr(arg, 16));
      } else {
        emitLine(arg.is_null() ? "return;" : "return " + expr(arg, 16) + ";");
      }
      return;
    }
    if (t == "ExpressionStatement") {
      const Json& e = jGet(node, "expression");
      if (!isPy_ && jType(e) == "CallExpression" &&
          jType(jGet(e, "callee")) == "MemberExpression" &&
          !jGet(jGet(e, "callee"), "computed").as_bool() &&
          jType(jGet(jGet(e, "callee"), "object")) == "Identifier" &&
          jStr(jGet(jGet(e, "callee"), "object"), "name") == "console" &&
          jStr(jGet(jGet(e, "callee"), "property"), "name") == "log") {
        counts_.outputs += 1;
        needs_.cout = true;
        const std::vector<Json>& args = jArr(e, "arguments");
        if (args.empty()) {
          emitLine("std::cout << std::endl;");
          return;
        }
        for (size_t ii = 0; ii < args.size(); ++ii) {
          const Json& a = args[ii];
          if (jType(a) == "SpreadElement") {
            unsupportedStmt("spread arguments to console.log",
                            "CallExpression");
            return;
          }
          std::optional<std::string> piece;
          const Json& av = jGet(a, "value");
          std::optional<std::string> at = inferType(a, ctx_);
          if (jType(a) == "Literal" && av.is_null()) {
            piece = "\"null\"";
          } else if (jType(a) == "Literal" && av.is_bool()) {
            piece = av.as_bool() ? "\"true\"" : "\"false\"";
          } else if (at && *at == "bool") {
            piece = "((" + expr(a, 16) + ") ? \"true\" : \"false\")";
          } else if (at && *at == "double") {
            needs_.jsnum = true;
            piece = "__iroh_jsnum(" + expr(a, 16) + ")";
          } else if (jType(a) == "ArrayExpression" ||
                     (at && startsWith(*at, "std::vector<"))) {
            needs_.vectorHelper = true;
            emitLine("__iroh_print_vec(" + expr(a, 16) + ");");
          } else {
            piece = expr(a, 16);
          }
          if (piece) emitLine("std::cout << " + *piece + ";");
          if (ii + 1 < args.size()) emitLine("std::cout << \" \";");
        }
        emitLine("std::cout << std::endl;");
        return;
      }
      if (isPy_ && jType(e) == "UpdateExpression") {
        emitLine(expr(jGet(e, "argument"), 16) +
                 (jStr(e, "operator") == "++" ? " += 1" : " -= 1"));
        return;
      }
      if (isPy_) {
        emitLine(expr(e, 16));
      } else {
        emitLine(expr(e, 16) + ";");
      }
      return;
    }
    if (t == "IfStatement") {
      counts_.conditionals += 1;
      const Json& test = jGet(node, "test");
      const Json& cons = jGet(node, "consequent");
      const Json& alt = jGet(node, "alternate");
      if (isPy_) {
        emitLine("if " + expr(test, 16) + ":");
        emitBodyLike(cons);
        const Json* cur = &alt;
        while (!cur->is_null()) {
          if (jType(*cur) == "IfStatement") {
            emitLine("elif " + expr(jGet(*cur, "test"), 16) + ":");
            emitBodyLike(jGet(*cur, "consequent"));
            cur = &jGet(*cur, "alternate");
          } else {
            emitLine("else:");
            emitBodyLike(*cur);
            break;
          }
        }
      } else {
        emitLine("if (" + expr(test, 16) + ") {");
        emitBodyLike(cons);
        emitLine("}");
        if (!alt.is_null()) {
          if (jType(alt) == "IfStatement") {
            lines_.back() = indentStr() + "} else if (" +
                            expr(jGet(alt, "test"), 16) + ") {";
            emitBodyLike(jGet(alt, "consequent"));
            emitLine("}");
            const Json& altAlt = jGet(alt, "alternate");
            if (!altAlt.is_null()) {
              lines_.back() = indentStr() + "} else {";
              emitBodyLike(altAlt);
              emitLine("}");
            }
          } else {
            lines_.back() = indentStr() + "} else {";
            emitBodyLike(alt);
            emitLine("}");
          }
        }
      }
      return;
    }
    if (t == "ForStatement") {
      counts_.loops += 1;
      const Json& body = jGet(node, "body");
      if (isPy_) {
        std::optional<ForPat> pat = forLoopPattern(node);
        if (!pat) {
          unsupportedStmt(
              "for loop is not a simple numeric loop (v1 supports for "
              "(let i = A; i <op> B; i++/i--/i+=k))",
              "ForStatement");
          return;
        }
        std::string start = expr(pat->start, 16);
        std::string end = expr(pat->end, 16);
        std::string rangeArgs = start + ", " + end;
        if (pat->op == "<=") rangeArgs = start + ", " + end + " + 1";
        else if (pat->op == ">=") rangeArgs = start + ", " + end + " - 1";
        if (pat->step != 1 && pat->step != -1) {
          rangeArgs += ", " + jsNumToString(pat->step);
        } else if (pat->op == ">" || pat->op == ">=") {
          rangeArgs += ", -1";
        }
        emitLine("for " + pat->name + " in range(" + rangeArgs + "):");
        emitBodyLike(body);
      } else {
        std::string init;
        const Json& initNode = jGet(node, "init");
        if (!initNode.is_null()) {
          if (jType(initNode) == "VariableDeclaration") {
            const std::vector<Json>& decls = jArr(initNode, "declarations");
            if (decls.size() != 1) {
              unsupportedStmt(
                  "for loop with multiple init declarations (v1 supports "
                  "one)",
                  "ForStatement");
              return;
            }
            const Json& d = decls[0];
            if (jGet(d, "init").is_null()) {
              unsupportedStmt("for loop with an uninitialised init variable",
                              "ForStatement");
              return;
            }
            init = "auto " + jStr(jGet(d, "id"), "name") + " = " +
                   expr(jGet(d, "init"), 16);
          } else {
            init = expr(initNode, 16);
          }
        }
        const Json& test = jGet(node, "test");
        const Json& upd = jGet(node, "update");
        emitLine("for (" + init + "; " +
                 (test.is_null() ? std::string() : expr(test, 16)) + "; " +
                 (upd.is_null() ? std::string() : expr(upd, 16)) + ") {");
        emitBodyLike(body);
        emitLine("}");
      }
      return;
    }
    if (t == "ForOfStatement") {
      counts_.loops += 1;
      const Json& left = jGet(node, "left");
      std::string target;
      if (jHas(left, "declarations")) {
        const std::vector<Json>& decls = jArr(left, "declarations");
        target = decls.empty() ? "?"
                               : jStr(jGet(decls[0], "id"), "name");
      } else {
        target = jHas(left, "name") ? jStr(left, "name") : "?";
      }
      const Json& body = jGet(node, "body");
      if (isPy_) {
        emitLine("for " + target + " in " + expr(jGet(node, "right"), 16) +
                 ":");
        emitBodyLike(body);
      } else {
        std::string iterText = expr(jGet(node, "right"), 16);
        if (jType(jGet(node, "right")) == "Literal" &&
            jGet(jGet(node, "right"), "value").is_string()) {
          iterText = "std::string(" + iterText + ")";
        }
        emitLine("for (auto " + target + " : " + iterText + ") {");
        emitBodyLike(body);
        emitLine("}");
      }
      return;
    }
    if (t == "ForInStatement") {
      unsupportedStmt("for-in loops are not in the v1 scope", "ForInStatement");
      return;
    }
    if (t == "WhileStatement") {
      counts_.loops += 1;
      if (isPy_) {
        emitLine("while " + expr(jGet(node, "test"), 16) + ":");
      } else {
        emitLine("while (" + expr(jGet(node, "test"), 16) + ") {");
      }
      emitBodyLike(jGet(node, "body"));
      if (!isPy_) emitLine("}");
      return;
    }
    if (t == "DoWhileStatement") {
      counts_.loops += 1;
      const Json& body = jGet(node, "body");
      if (isPy_) {
        emitLine("while True:");
        indentLevel_ += 1;
        if (jType(body) == "BlockStatement") {
          for (const Json& s : jArr(body, "body")) stmt(s);
        } else {
          stmt(body);
        }
        emitLine("if not (" + expr(jGet(node, "test"), 16) + "):");
        indentLevel_ += 1;
        emitLine("break");
        indentLevel_ -= 2;
      } else {
        emitLine("do {");
        emitBodyLike(body);
        emitLine("} while (" + expr(jGet(node, "test"), 16) + ");");
      }
      return;
    }
    if (t == "SwitchStatement") {
      counts_.conditionals += 1;
      const std::vector<Json>& cases = jArr(node, "cases");
      if (isPy_) {
        bool ok = true;
        for (const Json& c : cases) {
          const std::vector<Json>& cons = jArr(c, "consequent");
          if (cons.empty()) {
            ok = false;
            break;
          }
          std::string lastType = jType(cons.back());
          if (lastType != "BreakStatement" && lastType != "ReturnStatement" &&
              lastType != "ThrowStatement") {
            ok = false;
            break;
          }
        }
        if (!ok) {
          unsupportedStmt(
              "switch with fallthrough cannot be translated to Python "
              "(no fallthrough in if/elif chains)",
              "SwitchStatement");
          return;
        }
        for (size_t ii = 0; ii < cases.size(); ++ii) {
          const Json& c = cases[ii];
          const Json& ctest = jGet(c, "test");
          if (ctest.is_null()) {
            emitLine("else:");
          } else {
            emitLine(std::string(ii == 0 ? "if " : "elif ") +
                     expr(jGet(node, "discriminant"), 16) + " == " +
                     expr(ctest, 16) + ":");
          }
          indentLevel_ += 1;
          for (const Json& s : jArr(c, "consequent")) {
            if (jType(s) == "BreakStatement") continue;
            stmt(s);
          }
          indentLevel_ -= 1;
        }
      } else {
        emitLine("switch (" + expr(jGet(node, "discriminant"), 16) + ") {");
        indentLevel_ += 1;
        for (const Json& c : cases) {
          const Json& ctest = jGet(c, "test");
          if (ctest.is_null()) {
            emitLine("default:");
          } else {
            emitLine("case " + expr(ctest, 16) + ":");
          }
          indentLevel_ += 1;
          for (const Json& s : jArr(c, "consequent")) stmt(s);
          indentLevel_ -= 1;
        }
        indentLevel_ -= 1;
        emitLine("}");
      }
      return;
    }
    if (t == "TryStatement") {
      const Json& handler = jGet(node, "handler");
      const Json& finalizer = jGet(node, "finalizer");
      if (isPy_) {
        emitLine("try:");
        emitBody(jGet(node, "block"));
        if (!handler.is_null()) {
          const Json& param = jGet(handler, "param");
          if (!param.is_null()) {
            emitLine("except Exception as " + jStr(param, "name") + ":");
          } else {
            emitLine("except Exception:");
          }
          emitBody(jGet(handler, "body"));
        }
        if (!finalizer.is_null()) {
          emitLine("finally:");
          emitBody(finalizer);
        }
      } else {
        if (!finalizer.is_null()) {
          unsupportedStmt(
              "try/finally has no C++ equivalent in v1 (C++ has no finally)",
              "TryStatement");
          return;
        }
        emitLine("try {");
        emitBody(jGet(node, "block"));
        emitLine("}");
        if (!handler.is_null()) {
          const Json& param = jGet(handler, "param");
          if (!param.is_null()) {
            emitLine("catch (const std::exception& " + jStr(param, "name") +
                     ") {");
          } else {
            emitLine("catch (const std::exception&) {");
          }
          emitBody(jGet(handler, "body"));
          emitLine("}");
        }
      }
      return;
    }
    if (t == "ThrowStatement") {
      const Json& arg = jGet(node, "argument");
      if (jType(arg) == "Literal" && jGet(arg, "value").is_string()) {
        if (isPy_) {
          emitLine("raise Exception(" +
                   jsJsonStringify(jGet(arg, "value")) + ")");
        } else {
          emitLine("throw std::runtime_error(" +
                   jsJsonStringify(jGet(arg, "value")) + ");");
        }
      } else {
        unsupportedStmt("throw of a non-string value is not in the v1 scope",
                        "ThrowStatement");
      }
      return;
    }
    if (t == "BreakStatement") {
      emitLine(isPy_ ? "break" : "break;");
      return;
    }
    if (t == "ContinueStatement") {
      emitLine(isPy_ ? "continue" : "continue;");
      return;
    }
    if (t == "EmptyStatement" || t == "DebuggerStatement") return;
    if (t == "ImportDeclaration" || t == "ExportNamedDeclaration" ||
        t == "ExportDefaultDeclaration" || t == "ExportAllDeclaration") {
      unsupportedStmt(t + " is not in the v1 scope (translate scripts, not "
                          "modules)",
                      t);
      return;
    }
    if (t == "ClassDeclaration" || t == "LabeledStatement") {
      unsupportedStmt(t + " is not in the v1 scope", t);
      return;
    }
    unsupportedStmt("statement " + t + " is not in the v1 scope", t);
  }

  bool isPy_;
  Report& report_;
  const TypeHints* hints_;
  std::vector<std::string> lines_;
  long indentLevel_ = 0;
  JsNeeds needs_;
  std::set<std::string> noted_;
  JsCounts counts_;
  TypeCtx ctx_;
};

// ------------------------------------------------------------------
// verifyEmittedPython (the 1.1.1 verify block, Python leg only).
// ------------------------------------------------------------------

struct PyProbe {
  bool probed = false;
  bool missing = false;
  std::string cmd;
  std::string version;
};

inline PyProbe& pyProbeCache() {
  static PyProbe cache;
  return cache;
}

inline void verifyEmittedPython(Report& report, const std::string& code,
                                const JsOptions& options) {
  report.hasVerify = true;
  if (options.verifySet && !options.verify) {
    report.verify.attempted = false;
    report.verify.hasRun = false;
    report.verify.hasReason = true;
    report.verify.reason = "verify disabled (options.verify: false)";
    return;
  }
  PyProbe& probe = pyProbeCache();
  if (!probe.probed) {
    probe.probed = true;
    const char* env = std::getenv("IROH_PYTHON");
    probe.cmd = (env && *env) ? env : "python3";
    JsCapture cap = runCaptureTimeout({probe.cmd, "--version"}, "", 10000);
    if (!cap.spawnFailed && cap.exited && cap.exitCode == 0) {
      std::string v = trimStr(cap.out + cap.err);
      if (startsWith(v, "Python ")) v = v.substr(7);
      probe.version = v;
      probe.missing = false;
    } else {
      probe.missing = true;
    }
  }
  if (probe.missing) {
    report.verify.attempted = false;
    report.verify.hasRun = false;
    report.verify.hasReason = true;
    report.verify.reason = "no " + probe.cmd + " on PATH";
    return;
  }
  JsCapture run = runCaptureTimeout({probe.cmd, "-"}, code, 10000);
  report.verify.attempted = true;
  report.verify.hasInterpreter = true;
  report.verify.interpreter = probe.version;
  if (run.spawnFailed) {
    report.verify.hasRun = true;
    report.verify.ran = false;
    report.verify.hasStderr = true;
    report.verify.stderrText =
        "verify spawn failed: " + std::string(std::strerror(run.spawnErrno));
    return;
  }
  if (run.timedOut) {
    report.verify.hasRun = true;
    report.verify.ran = false;
    report.verify.hasStderr = true;
    report.verify.stderrText =
        "verify timed out after 10 s (emitted program did not finish)";
    return;
  }
  if (run.exited && run.exitCode == 0) {
    report.verify.hasRun = true;
    report.verify.ran = true;
    report.verify.hasExit = true;
    report.verify.exitCode = 0;
    return;
  }
  report.verify.hasRun = true;
  report.verify.ran = false;
  if (run.exited) {
    report.verify.hasExit = true;
    report.verify.exitCode = run.exitCode;
  }
  report.verify.hasStderr = true;
  report.verify.stderrText = run.err;
}

// ------------------------------------------------------------------
// translateFromJS.
// ------------------------------------------------------------------

// The shared translateFromJS front half: parse + evidence.
struct JsFront {
  JsHelperResult helper;
  TraceEnv env;
};

inline JsFront runJsFront(const std::string& code, const JsOptions& options,
                          Report& report) {
  std::string evidenceMode =
      options.evidenceSet ? options.evidence : "trace";
  JsFront front;
  front.helper = runJsHelper(code, evidenceMode, options);
  if (front.helper.hasParseError) {
    throw std::runtime_error(front.helper.parseError);
  }
  if (evidenceMode != "trace" && evidenceMode != "none") {
    throw std::runtime_error(
        "Iroh.translate: options.evidence must be 'trace' or 'none'");
  }
  Json events = Json();
  if (evidenceMode == "none") {
    report.notes.push_back(
        "Dynamic trace evidence skipped (options.evidence: 'none'); types "
        "come from static inference or hints only.");
  } else if (front.helper.hasEvidenceError) {
    report.notes.push_back("Dynamic trace evidence unavailable (" +
                           front.helper.evidenceError +
                           "); types come from static inference or hints "
                           "only.");
  } else {
    events = front.helper.events;
  }
  front.env = buildTraceEnv(events);
  return front;
}

// The shared translateFromJS tail: clean entries, trace
// observations, and the verify block.
inline void finishJsOut(Report& report, const Json& ast, const TraceEnv& env,
                        const JsCounts& c, const std::string& to,
                        const JsOptions& options,
                        const std::string& emittedText) {
  if (c.functions > 0) {
    report.clean.push_back(
        {"functions", c.functions, "function declarations translated"});
  }
  if (c.variables > 0) {
    report.clean.push_back(
        {"variables", c.variables, "variable declarations translated"});
  }
  if (c.loops > 0) {
    report.clean.push_back(
        {"loops", c.loops, "for / while / do-while loops translated"});
  }
  if (c.conditionals > 0) {
    report.clean.push_back(
        {"conditionals", c.conditionals, "if / switch statements translated"});
  }
  if (c.outputs > 0) {
    report.clean.push_back(
        {"console-output", c.outputs, "console.log calls translated"});
  }
  if (!env.ifOutcomes.empty()) {
    long oneSided = 0;
    for (const auto& kv : env.ifOutcomes) {
      if (kv.second.first == 0 || kv.second.second == 0) oneSided += 1;
    }
    report.notes.push_back(
        std::to_string(env.ifOutcomes.size()) +
        " if-statement(s) evaluated in the trace; " +
        std::to_string(oneSided) +
        " never took one arm (both arms were still translated statically).");
  }
  std::vector<std::string> uncalled;
  for (const Json& s : jArr(ast, "body")) {
    if (jType(s) == "FunctionDeclaration") {
      std::string name = jStr(jGet(s, "id"), "name");
      if (!env.called.count(name)) uncalled.push_back(name);
    }
  }
  if (!uncalled.empty()) {
    if (to == "cpp") {
      report.notes.push_back(
          "Function(s) never called in the trace (" +
          joinLines(uncalled, ", ") +
          "): C++ parameter types for them came from a type hint, or the "
          "function was reported unsupported.");
    } else {
      report.notes.push_back(
          "Function(s) never called in the trace (" +
          joinLines(uncalled, ", ") +
          "): parameter types for them came from a type hint, or were "
          "omitted.");
    }
  }
  report.hasVerify = true;
  if (to == "python") {
    if (report.ok) {
      verifyEmittedPython(report, emittedText, options);
    } else {
      report.verify.attempted = false;
      report.verify.hasRun = false;
      report.verify.hasReason = true;
      report.verify.reason =
          "translation incomplete (unsupported constructs); emitted code "
          "is a stub, not run";
    }
  } else {
    report.verify.attempted = false;
    report.verify.hasRun = false;
    report.verify.hasReason = true;
    report.verify.reason = "verify is only implemented for the Python leg";
  }
}

inline Result translate_from_js(const std::string& code, const std::string& to,
                                const JsOptions& options) {
  Report report;
  report.from = "javascript";
  report.to = to;
  report.staticOnly = false;
  JsFront front = runJsFront(code, options, report);
  JsEmitter emitter(to, report, front.env,
                    options.hasTypes ? &options.types : nullptr);
  JsEmitter::Out out = emitter.run(front.helper.ast);
  finishJsOut(report, front.helper.ast, front.env, out.counts, to, options,
              out.text);
  return {out.text, report};
}

// ------------------------------------------------------------------
// makeIrohJSEmitter: JavaScript -> IrohScript / BASIC.
// ------------------------------------------------------------------

// Map a C++ type (the spelling buildTraceEnv / inferType produce)
// to the IrohScript type name; nullopt means "no annotation".
inline std::optional<std::string> irohTypeOfCpp(
    const std::optional<std::string>& cppType) {
  if (!cppType) return std::nullopt;
  if (*cppType == "int") return std::string("Int");
  if (*cppType == "double") return std::string("Float");
  if (*cppType == "std::string") return std::string("String");
  if (*cppType == "bool") return std::string("Bool");
  if (startsWith(*cppType, "std::vector<") && !cppType->empty() &&
      cppType->back() == '>') {
    std::optional<std::string> inner =
        irohTypeOfCpp(cppType->substr(12, cppType->size() - 13));
    if (inner) return "Vector<" + *inner + ">";
    return std::nullopt;
  }
  return std::nullopt;
}

inline std::string trimBoth(const std::string& s) {
  size_t b = s.find_first_not_of(" \t\r\n\f\v");
  if (b == std::string::npos) return "";
  size_t e = s.find_last_not_of(" \t\r\n\f\v");
  return s.substr(b, e - b + 1);
}

class IrohJsEmitter {
 public:
  IrohJsEmitter(const std::string& target, Report& report,
                const TraceEnv& env, const TypeHints* hints)
      : target_(target),
        isIroh_(target == "irohscript"),
        report_(report),
        env_(env),
        hints_(hints) {
    for (const auto& kv : env.vars) {
      if (kv.second.type) ctxVars_[kv.first] = *kv.second.type;
    }
    if (hints_) {
      for (const auto& kv : hints_->variables) ctxVars_[kv.first] = kv.second;
    }
  }

  struct Out {
    std::string text;
    JsCounts counts;
  };

  Out run(const Json& ast) {
    collectNames(ast);
    std::vector<Json> fns;
    std::vector<Json> rest;
    for (const Json& s : jArr(ast, "body")) {
      if (jType(s) == "FunctionDeclaration") {
        fns.push_back(s);
      } else {
        rest.push_back(s);
      }
    }
    if (isIroh_) {
      for (const Json& fn : fns) emitFunction(fn, jStr(jGet(fn, "id"), "name"));
      if (!fns.empty() && !rest.empty()) lines_.push_back("");
      for (const Json& s : rest) stmt(s);
      return {joinLines(lines_, "\n") + "\n", counts_};
    }
    // BASIC: functions first (they only register subroutines),
    // then the mainline, then the numbered subroutine blocks.
    for (const Json& fn : fns) emitFunction(fn, jStr(jGet(fn, "id"), "name"));
    for (const Json& s : rest) stmt(s);
    if (!subroutines_.empty()) {
      std::string last;
      for (long ii = static_cast<long>(lines_.size()) - 1; ii >= 0; --ii) {
        std::string t = trimBoth(lines_[static_cast<size_t>(ii)]);
        if (!t.empty()) {
          last = t;
          break;
        }
      }
      if (last != "END" && last != "STOP") lines_.push_back("END");
    }
    // Index loop over a copy: emitting a body can register more
    // subroutines (a nested declaration), and JS's loop re-reads
    // the length each pass.
    for (size_t si = 0; si < subroutines_.size(); ++si) {
      const Sub sub = subroutines_[si];
      long startLine = subLines_[sub.name];
      std::vector<std::string> saved = lines_;
      lines_.clear();
      hasCurrentSub_ = true;
      currentSub_ = sub.name;
      if (sub.stub) {
        emitLine("PRINT " + basicQuote("IrohRedux: recursive function '" +
                                       sub.name +
                                       "' cannot be a BASIC GOSUB "
                                       "subroutine"));
        emitLine("END");
      } else {
        for (size_t jj = 0; jj < sub.params.size(); ++jj) {
          emitLine("LET " + sub.params[jj] + " = __arg" +
                   std::to_string(jj));
        }
        emitBody(jGet(sub.node, "body"));
      }
      hasCurrentSub_ = false;
      std::vector<std::string> bodyLines = lines_;
      lines_ = saved;
      lines_.push_back("");
      for (size_t jj = 0; jj < bodyLines.size(); ++jj) {
        lines_.push_back(std::to_string(startLine + static_cast<long>(jj) * 10) +
                         " " + trimBoth(bodyLines[jj]));
      }
    }
    return {joinLines(lines_, "\n") + "\n", counts_};
  }

 private:
  struct Sub {
    Json node;
    std::string name;
    std::vector<std::string> params;
    bool stub = false;
  };
  struct Lift {
    std::string fn;
    std::vector<Json> args;
    std::string temp;
  };
  struct ForPat {
    std::string name;
    Json start;
    std::string op;
    Json end;
    double step;
  };

  std::string indentStr() const {
    std::string out;
    for (long i = 0; i < indentLevel_ * 2; ++i) out += " ";
    return out;
  }
  void emitLine(const std::string& text) {
    lines_.push_back(indentStr() + text);
  }
  void noteOnce(const std::string& key, const std::string& text) {
    if (!noted_.count(key)) {
      noted_.insert(key);
      report_.notes.push_back(text);
    }
  }
  void assumeOnce(const std::string& key, const std::string& what,
                  const std::string& evidence) {
    if (!noted_.count(key)) {
      noted_.insert(key);
      report_.assumptions.push_back({what, evidence});
    }
  }
  void markUnsupported(const std::string& construct,
                       const std::string& message) {
    report_.ok = false;
    report_.unsupported.push_back({construct, message});
  }
  void stubStmt(const std::string& detail, const std::string& construct) {
    markUnsupported(construct, detail);
    if (isIroh_) {
      emitLine("__iroh_unsupported(" + jsQuoted(detail) + ");");
    } else {
      emitLine("PRINT " + basicQuote("IrohRedux: " + detail));
      emitLine("END");
    }
  }
  std::string stubExpr(const std::string& detail,
                       const std::string& construct) {
    markUnsupported(construct, detail);
    if (isIroh_) return "__iroh_unsupported(" + jsQuoted(detail) + ")";
    return "(1 / 0)";
  }
  static std::string basicQuote(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
      if (c == '"') {
        out += "\"\"";
      } else {
        out += c;
      }
    }
    out += "\"";
    return out;
  }

  TypeCtx typeCtx() const {
    TypeCtx ctx;
    ctx.vars = ctxVars_;
    return ctx;
  }
  // JS irohTypeOf: inferType with a ctx that has no funcs map —
  // an Identifier callee anywhere inferType visits throws, and
  // the caller treats the throw as "no type" (the poison flag).
  std::optional<std::string> inferWrapped(const Json& node) {
    bool poison = false;
    std::optional<std::string> t = inferType(node, typeCtx(), &poison);
    if (poison) return std::nullopt;
    return t;
  }
  std::optional<std::string> irohTypeOf(const Json& node) {
    return irohTypeOfCpp(inferWrapped(node));
  }
  std::optional<std::string> paramType(const std::string& fnName, size_t idx,
                                       const Json* node) {
    if (hints_ && hints_->functions.count(fnName)) {
      const FuncHint& h = hints_->functions.at(fnName);
      if (h.hasParams && idx < h.params.size() && !h.params[idx].empty()) {
        return irohTypeOfCpp(h.params[idx]);
      }
    }
    auto fit = env_.funcs.find(fnName);
    if (fit != env_.funcs.end() && fit->second.hasArgs &&
        idx < fit->second.args.size()) {
      return irohTypeOfCpp(cppTypeOfValue(fit->second.args[idx]));
    }
    if (node) return irohTypeOf(*node);
    return std::nullopt;
  }

  void collectNames(const Json& node) {
    if (node.is_array()) {
      for (const Json& e : node.as_array()) collectNames(e);
      return;
    }
    if (!node.is_object()) return;
    if (jType(node) == "Identifier") {
      programNames_.insert(jStr(node, "name"));
    }
    for (const auto& kv : node.as_object()) {
      if (kv.second.is_object() || kv.second.is_array()) {
        collectNames(kv.second);
      }
    }
  }
  std::string mintForOfName(const std::string& kind) {
    while (true) {
      forOfCounter_ += 1;
      std::string name = "__for_of_" + kind + "_" + std::to_string(forOfCounter_);
      if (!programNames_.count(name)) {
        programNames_.insert(name);
        return name;
      }
    }
  }
  std::string mintDoWhileFlag() {
    while (true) {
      doWhileFlagCounter_ += 1;
      std::string name = "__do_while_flag_" + std::to_string(doWhileFlagCounter_);
      if (!programNames_.count(name)) {
        programNames_.insert(name);
        return name;
      }
    }
  }

  std::string expr(const Json& node, long parentPrec) {
    if (node.is_null() || jType(node).empty()) return "undefined";
    std::string t = jType(node);
    long prec = precedenceOf(node);
    std::string out;
    if (t == "Literal") {
      const Json& v = jGet(node, "value");
      if (v.is_string()) {
        out = isIroh_ ? jsJsonStringify(v) : basicQuote(v.as_string());
      } else if (v.is_number()) {
        out = jsNumToString(v.as_number());
      } else if (v.is_bool()) {
        out = isIroh_ ? (v.as_bool() ? "True" : "False")
                      : (v.as_bool() ? "-1" : "0");
      } else if (v.is_null()) {
        out = stubExpr("null has no equivalent in " + target_, "Literal");
      } else {
        out = jsJsonStringify(v);
      }
    } else if (t == "Identifier") {
      out = jStr(node, "name");
    } else if (t == "BinaryExpression" || t == "LogicalExpression") {
      std::string op = jStr(node, "operator");
      const Json& left = jGet(node, "left");
      const Json& right = jGet(node, "right");
      if (op == "%") {
        assumeOnce("js-mod",
                   "JavaScript % truncates toward zero; " +
                       std::string(isIroh_ ? "IrohScript" : "BASIC") +
                       " % floors (Python-style); results differ when the "
                       "left operand is negative",
                   "IrohScript/BASIC % is Python-style floored modulo "
                   "(bootstrap interpreter, basic.py); JavaScript % "
                   "truncates toward zero");
        out = expr(left, prec) + " % " + expr(right, prec + 1);
      } else if (op == "**") {
        out = stubExpr("the ** operator has no equivalent in " + target_,
                       "BinaryExpression");
      } else if (op == "==" || op == "!=") {
        assumeOnce("loose-eq",
                   "JavaScript loose equality (==/!=) is translated as "
                   "strict equality (===/!==); values of different types "
                   "compare differently",
                   "no loose-equality operator exists in " + target_);
        std::string jsOp = op == "==" ? (isIroh_ ? "==" : "=")
                                      : (isIroh_ ? "!=" : "<>");
        out = expr(left, prec) + " " + jsOp + " " + expr(right, prec + 1);
      } else if (op == "===" || op == "!==") {
        std::string jsOp = op == "===" ? (isIroh_ ? "==" : "=")
                                       : (isIroh_ ? "!=" : "<>");
        out = expr(left, prec) + " " + jsOp + " " + expr(right, prec + 1);
      } else if (op == "&&" || op == "||") {
        std::string jsOp = op == "&&" ? "AND" : "OR";
        out = expr(left, prec) + " " + jsOp + " " + expr(right, prec + 1);
      } else if (op == "instanceof" || op == "in") {
        out = stubExpr("the " + op + " operator has no equivalent in " +
                           target_,
                       "BinaryExpression");
      } else {
        out = expr(left, prec) + " " + op + " " + expr(right, prec + 1);
      }
    } else if (t == "UnaryExpression") {
      std::string op = jStr(node, "operator");
      if (op == "!") {
        out = "NOT " + expr(jGet(node, "argument"), 6);
      } else if (op == "-") {
        out = "-" + expr(jGet(node, "argument"), 6);
      } else {
        out = stubExpr("unary " + op + " has no equivalent in " + target_,
                       "UnaryExpression");
      }
    } else if (t == "CallExpression") {
      const Json& callee = jGet(node, "callee");
      if (isConsoleLog(node)) {
        out = stubExpr("console.log as a value (not a statement) has no "
                       "equivalent in " +
                           target_,
                       "CallExpression");
      } else if (jType(callee) == "Identifier") {
        std::vector<std::string> parts;
        for (const Json& a : jArr(node, "arguments")) {
          parts.push_back(expr(a, 0));
        }
        out = jStr(callee, "name") + "(" + joinLines(parts, ", ") + ")";
      } else if (jType(callee) == "MemberExpression" &&
                 !jGet(callee, "computed").as_bool()) {
        if (!isIroh_) {
          out = stubExpr("method calls have no equivalent in BASIC",
                         "CallExpression");
        } else {
          std::vector<std::string> parts;
          for (const Json& a : jArr(node, "arguments")) {
            parts.push_back(expr(a, 0));
          }
          out = expr(jGet(callee, "object"), 7) + "." +
                jStr(jGet(callee, "property"), "name") + "(" +
                joinLines(parts, ", ") + ")";
          noteOnce("member-call",
                   "a method call was translated as a dotted call; the "
                   "callee must be a plain function at runtime");
        }
      } else {
        out = stubExpr("computed or indirect calls are not in the v1 scope",
                       "CallExpression");
      }
    } else if (t == "MemberExpression") {
      if (jGet(node, "computed").as_bool()) {
        if (isIroh_) {
          out = stubExpr("computed member access (arrays) has no equivalent "
                         "in IrohScript v1",
                         "MemberExpression");
        } else {
          out = expr(jGet(node, "object"), 7) + "(" +
                expr(jGet(node, "property"), 0) + ")";
        }
      } else {
        out = expr(jGet(node, "object"), 7) + "." +
              jStr(jGet(node, "property"), "name");
      }
    } else if (t == "ArrayExpression") {
      out = stubExpr("array literals are only supported as a variable "
                     "initializer for BASIC; use a variable declaration",
                     "ArrayExpression");
    } else if (t == "ConditionalExpression") {
      out = stubExpr("the ?: operator has no equivalent in " + target_,
                     "ConditionalExpression");
    } else if (t == "TemplateLiteral") {
      out = stubExpr("template literals have no equivalent in " + target_,
                     "TemplateLiteral");
    } else if (t == "UpdateExpression") {
      out = stubExpr("++ / -- as a value has no equivalent in " + target_ +
                         " (use it as a statement)",
                     "UpdateExpression");
    } else {
      out = stubExpr("expression " + t + " is not in the v1 scope", t);
    }
    if (prec < parentPrec) return "(" + out + ")";
    return out;
  }

  static bool isConsoleLog(const Json& node) {
    const Json& callee = jGet(node, "callee");
    return jType(node) == "CallExpression" &&
           jType(callee) == "MemberExpression" &&
           !jGet(callee, "computed").as_bool() &&
           jType(jGet(callee, "object")) == "Identifier" &&
           jStr(jGet(callee, "object"), "name") == "console" &&
           jStr(jGet(callee, "property"), "name") == "log";
  }
  static bool isProcessExit(const Json& node) {
    const Json& callee = jGet(node, "callee");
    return jType(node) == "CallExpression" &&
           jType(callee) == "MemberExpression" &&
           !jGet(callee, "computed").as_bool() &&
           jType(jGet(callee, "object")) == "Identifier" &&
           jStr(jGet(callee, "object"), "name") == "process" &&
           jStr(jGet(callee, "property"), "name") == "exit";
  }

  std::optional<ForPat> forLoopPattern(const Json& node) {
    ForPat pat;
    const Json& init = jGet(node, "init");
    if (jType(init) == "VariableDeclaration") {
      const std::vector<Json>& decls = jArr(init, "declarations");
      if (decls.size() != 1) return std::nullopt;
      const Json& d = decls[0];
      if (jType(jGet(d, "id")) != "Identifier" ||
          jGet(d, "init").is_null()) {
        return std::nullopt;
      }
      pat.name = jStr(jGet(d, "id"), "name");
      pat.start = jGet(d, "init");
    } else if (jType(init) == "AssignmentExpression" &&
               jStr(init, "operator") == "=" &&
               jType(jGet(init, "left")) == "Identifier") {
      pat.name = jStr(jGet(init, "left"), "name");
      pat.start = jGet(init, "right");
    } else {
      return std::nullopt;
    }
    const Json& test = jGet(node, "test");
    if (jType(test) != "BinaryExpression") return std::nullopt;
    if (jType(jGet(test, "left")) != "Identifier" ||
        jStr(jGet(test, "left"), "name") != pat.name) {
      return std::nullopt;
    }
    std::string op = jStr(test, "operator");
    if (op != "<" && op != "<=" && op != ">" && op != ">=") {
      return std::nullopt;
    }
    pat.op = op;
    pat.end = jGet(test, "right");
    const Json& upd = jGet(node, "update");
    if (upd.is_null()) return std::nullopt;
    if (jType(upd) == "UpdateExpression" &&
        jType(jGet(upd, "argument")) == "Identifier" &&
        jStr(jGet(upd, "argument"), "name") == pat.name) {
      pat.step = jStr(upd, "operator") == "++" ? 1 : -1;
    } else if (jType(upd) == "AssignmentExpression" &&
               jType(jGet(upd, "left")) == "Identifier" &&
               jStr(jGet(upd, "left"), "name") == pat.name) {
      std::string uop = jStr(upd, "operator");
      const Json& rv = jGet(jGet(upd, "right"), "value");
      if (uop == "+=" && jType(jGet(upd, "right")) == "Literal" &&
          rv.is_number()) {
        pat.step = rv.as_number();
      } else if (uop == "-=" && jType(jGet(upd, "right")) == "Literal" &&
                 rv.is_number()) {
        pat.step = -rv.as_number();
      } else {
        return std::nullopt;
      }
    } else {
      return std::nullopt;
    }
    return pat;
  }

  void emitBody(const Json& block) {
    if (!jHas(block, "body")) return;
    indentLevel_ += 1;
    for (const Json& s : jArr(block, "body")) stmt(s);
    indentLevel_ -= 1;
  }
  // emitBody over a block-or-single-statement wrap (JS builds a
  // fake BlockStatement for a bare statement).
  void emitBodyWrapped(const Json& node) {
    if (jType(node) == "BlockStatement") {
      emitBody(node);
      return;
    }
    indentLevel_ += 1;
    stmt(node);
    indentLevel_ -= 1;
  }

  void emitFunction(const Json& fnNode, const std::string& fnName) {
    counts_.functions += 1;
    const std::vector<Json>& params = jArr(fnNode, "params");
    std::vector<std::string> paramStrs;
    bool hasNull = false;
    for (size_t idx = 0; idx < params.size(); ++idx) {
      const Json& p = params[idx];
      if (jType(p) != "Identifier") {
        hasNull = true;
        paramStrs.push_back("");
        continue;
      }
      if (isIroh_) {
        std::optional<std::string> t = paramType(fnName, idx, &p);
        paramStrs.push_back(t ? jStr(p, "name") + " : " + *t
                              : jStr(p, "name"));
      } else {
        paramStrs.push_back(jStr(p, "name"));
      }
    }
    if (hasNull) {
      stubStmt("function '" + fnName +
                   "' has non-identifier parameters, which are not in "
                   "the v1 scope",
               "FunctionDeclaration");
      return;
    }
    if (isIroh_) {
      emitLine("FUNCTION " + fnName + "(" + joinLines(paramStrs, ", ") + ")");
      emitBody(jGet(fnNode, "body"));
      emitLine("END FUNCTION");
      return;
    }
    if (!subLines_.count(fnName)) {
      subLines_[fnName] = subLineBase_;
      subLineBase_ += 1000;
    }
    if (callsItself(fnNode, fnName)) {
      markUnsupported(
          "FunctionDeclaration",
          "recursive function '" + fnName +
              "' cannot be a BASIC GOSUB subroutine (arguments and the "
              "return value share globals)");
      subroutines_.push_back({fnNode, fnName, paramStrs, true});
      return;
    }
    subroutines_.push_back({fnNode, fnName, paramStrs, false});
  }

  bool callsItself(const Json& fnNode, const std::string& fnName) {
    bool found = false;
    std::function<void(const Json&)> walk = [&](const Json& n) {
      if (found) return;
      if (n.is_array()) {
        for (const Json& e : n.as_array()) walk(e);
        return;
      }
      if (!n.is_object()) return;
      if (jType(n) == "CallExpression" &&
          jType(jGet(n, "callee")) == "Identifier" &&
          jStr(jGet(n, "callee"), "name") == fnName) {
        found = true;
        return;
      }
      for (const auto& kv : n.as_object()) walk(kv.second);
    };
    walk(jGet(fnNode, "body"));
    return found;
  }

  bool hasPlainCall(const Json& node) {
    bool found = false;
    std::function<void(const Json&)> walk = [&](const Json& n) {
      if (found) return;
      if (n.is_array()) {
        for (const Json& e : n.as_array()) walk(e);
        return;
      }
      if (!n.is_object()) return;
      std::string t = jType(n);
      if (t == "FunctionDeclaration" || t == "FunctionExpression" ||
          t == "ArrowFunctionExpression") {
        return;
      }
      if (t == "CallExpression" &&
          jType(jGet(n, "callee")) == "Identifier") {
        found = true;
        return;
      }
      for (const auto& kv : n.as_object()) walk(kv.second);
    };
    walk(node);
    return found;
  }

  // BASIC call lifting: clone the node, replace every plain call
  // with a temp identifier, and collect the GOSUB lifts.
  Json liftWalk(Json n, std::vector<Lift>& lifts, long& counter) {
    if (n.is_array()) {
      Json::Array arr = n.as_array();
      for (Json& e : arr) e = liftWalk(e, lifts, counter);
      n.value = arr;
      return n;
    }
    if (!n.is_object()) return n;
    std::string t = jType(n);
    if (t == "FunctionDeclaration" || t == "FunctionExpression" ||
        t == "ArrowFunctionExpression") {
      return n;
    }
    if (t == "CallExpression" &&
        jType(jGet(n, "callee")) == "Identifier") {
      Json::Array args = jGet(n, "arguments").is_array()
                             ? jGet(n, "arguments").as_array()
                             : Json::Array();
      for (Json& a : args) a = liftWalk(a, lifts, counter);
      counter += 1;
      std::string temp = "__tmp" + std::to_string(counter);
      std::vector<Json> argVec(args.begin(), args.end());
      lifts.push_back({jStr(jGet(n, "callee"), "name"), argVec, temp});
      Json id;
      id.value = Json::Object{{"type", mkJsonString("Identifier")},
                              {"name", mkJsonString(temp)}};
      return id;
    }
    Json::Object obj = n.as_object();
    for (auto& kv : obj) {
      if (kv.second.is_object() || kv.second.is_array()) {
        kv.second = liftWalk(kv.second, lifts, counter);
      }
    }
    n.value = obj;
    return n;
  }

  struct Lifted {
    Json node;
    std::vector<Lift> lifts;
  };
  Lifted liftCalls(const Json& node) {
    std::vector<Lift> lifts;
    long counter = 0;
    Json out = liftWalk(node, lifts, counter);
    return {out, lifts};
  }
  struct LiftedExpr {
    Json expr;
    std::vector<Lift> lifts;
  };
  LiftedExpr liftExpr(const Json& node) {
    Json wrapped;
    wrapped.value = Json::Object{{"type", mkJsonString("ExpressionStatement")},
                                 {"expression", node}};
    Lifted lifted = liftCalls(wrapped);
    return {jGet(lifted.node, "expression"), lifted.lifts};
  }
  void emitLifts(const std::vector<Lift>& lifts) {
    for (const Lift& lift : lifts) {
      if (!subLines_.count(lift.fn)) {
        stubStmt("call to '" + lift.fn +
                     "' cannot be a GOSUB subroutine (the function was "
                     "not declared in this program)",
                 "CallExpression");
        continue;
      }
      for (size_t jj = 0; jj < lift.args.size(); ++jj) {
        emitLine("LET __arg" + std::to_string(jj) + " = " +
                 expr(lift.args[jj], 0));
      }
      emitLine("GOSUB " + std::to_string(subLines_[lift.fn]));
      emitLine("LET " + lift.temp + " = __ret_" + lift.fn);
    }
  }

  std::string simpleExprText(const Json& node) {
    std::string t = jType(node);
    if (t == "Literal" || t == "Identifier") return expr(node, 0);
    return "(" + expr(node, 0) + ")";
  }

  // BASIC: render one IF branch on a single line, or nullopt.
  std::optional<std::string> inlineBranch(const Json& node) {
    std::vector<Json> stmts;
    if (jType(node) == "BlockStatement") {
      stmts = jArr(node, "body");
    } else {
      stmts = {node};
    }
    std::vector<std::string> saved = lines_;
    std::vector<std::string> parts;
    for (const Json& s : stmts) {
      if (hasPlainCall(s)) {
        lines_ = saved;
        return std::nullopt;
      }
      lines_.clear();
      size_t before = report_.unsupported.size();
      stmt(s);
      if (report_.unsupported.size() > before) {
        report_.unsupported.resize(before);
        lines_ = saved;
        return std::nullopt;
      }
      if (lines_.empty()) continue;
      if (lines_.size() != 1) {
        lines_ = saved;
        return std::nullopt;
      }
      parts.push_back(trimBoth(lines_[0]));
    }
    lines_ = saved;
    if (parts.empty()) return std::string("REM");
    return joinLines(parts, " : ");
  }

  void stmt(const Json& node) {
    std::string t = jType(node);
    if (t.empty()) return;
    if (t == "BlockStatement") {
      for (const Json& s : jArr(node, "body")) stmt(s);
      return;
    }
    if (t == "EmptyStatement") return;
    if (t == "VariableDeclaration") {
      std::string kind = jStr(node, "kind");
      for (const Json& decl : jArr(node, "declarations")) {
        Json d = decl;  // local copy: the BASIC leg rewrites init
        counts_.variables += 1;
        const Json& id = jGet(d, "id");
        if (jType(id) != "Identifier") {
          stubStmt("destructuring declaration is not in the v1 scope",
                   "VariableDeclaration");
          continue;
        }
        std::string name = jStr(id, "name");
        Json init = jGet(d, "init");
        if (!init.is_null() && jType(init) == "ArrowFunctionExpression") {
          Json fn;
          fn.value = Json::Object{{"type", mkJsonString("FunctionDeclaration")},
                                  {"id", id},
                                  {"params", jGet(init, "params")},
                                  {"body", jGet(init, "body")}};
          if (jType(jGet(init, "body")) != "BlockStatement") {
            Json ret;
            ret.value = Json::Object{
                {"type", mkJsonString("ReturnStatement")},
                {"argument", jGet(init, "body")}};
            Json blk;
            blk.value =
                Json::Object{{"type", mkJsonString("BlockStatement")},
                             {"body", mkJsonArray({ret})}};
            fn.value = Json::Object{
                {"type", mkJsonString("FunctionDeclaration")},
                {"id", id},
                {"params", jGet(init, "params")},
                {"body", blk}};
          }
          emitFunction(fn, name);
          continue;
        }
        if (!isIroh_ && !init.is_null()) {
          LiftedExpr lifted = liftExpr(init);
          emitLifts(lifted.lifts);
          init = lifted.expr;
        }
        if (!isIroh_ && !init.is_null() &&
            jType(init) == "ArrayExpression") {
          const std::vector<Json>& els = jArr(init, "elements");
          long n = static_cast<long>(els.size());
          if (n == 0) {
            stubStmt("an empty array has no BASIC DIM form",
                     "ArrayExpression");
            continue;
          }
          bool hasHole = false;
          for (const Json& el : els) {
            if (el.is_null()) hasHole = true;
          }
          if (hasHole) {
            stubStmt("a hole in an array literal has no BASIC equivalent",
                     "ArrayExpression");
            continue;
          }
          emitLine("DIM " + name + "(" + std::to_string(n - 1) + ")");
          for (long jj = 0; jj < n; ++jj) {
            emitLine(name + "(" + std::to_string(jj) + ") = " +
                     expr(els[static_cast<size_t>(jj)], 0));
          }
          declared_.insert(name);
          arrayLens_[name] = n;
          continue;
        }
        if (isIroh_) {
          std::optional<std::string> ann;
          if (!init.is_null()) ann = irohTypeOf(init);
          if (!ann && ctxVars_.count(name)) {
            ann = irohTypeOfCpp(ctxVars_[name]);
          }
          std::string kw = kind == "const" ? "CONST " : "LET ";
          emitLine(kw + name + (ann ? " : " + *ann : "") +
                   (init.is_null() ? "" : " = " + expr(init, 0)));
        } else {
          emitLine("LET " + name +
                   (init.is_null() ? " = 0" : " = " + expr(init, 0)));
        }
        declared_.insert(name);
        if (!init.is_null()) {
          std::optional<std::string> tt = inferWrapped(init);
          if (tt) ctxVars_[name] = *tt;
        }
        arrayLens_.erase(name);
      }
      return;
    }
    if (t == "FunctionDeclaration") {
      emitFunction(node, jStr(jGet(node, "id"), "name"));
      return;
    }
    if (t == "ReturnStatement") {
      const Json& arg = jGet(node, "argument");
      if (!isIroh_ && hasCurrentSub_) {
        if (!arg.is_null()) {
          LiftedExpr lifted = liftExpr(arg);
          emitLifts(lifted.lifts);
          emitLine("LET __ret_" + currentSub_ + " = " + expr(lifted.expr, 0));
        }
        emitLine("RETURN");
        return;
      }
      if (!isIroh_ && !hasCurrentSub_) {
        emitLine("END");
        return;
      }
      emitLine(arg.is_null() ? "RETURN" : "RETURN " + expr(arg, 0));
      return;
    }
    if (t == "ExpressionStatement") {
      const Json& e = jGet(node, "expression");
      if (isConsoleLog(e)) {
        counts_.outputs += 1;
        const std::vector<Json>& args = jArr(e, "arguments");
        if (isIroh_) {
          if (args.empty()) {
            emitLine("PRINT \"\"");
          } else if (args.size() == 1) {
            emitLine("PRINT " + expr(args[0], 0));
          } else {
            noteOnce("console-log-multi",
                     "console.log with several arguments prints each on "
                     "its own line in IrohScript (PRINT takes one value).");
            for (const Json& a : args) emitLine("PRINT " + expr(a, 0));
          }
        } else {
          Lifted lifted = liftCalls(node);
          emitLifts(lifted.lifts);
          const Json& le = jGet(lifted.node, "expression");
          const std::vector<Json>& largs = jArr(le, "arguments");
          std::vector<std::string> parts;
          for (size_t ii = 0; ii < largs.size(); ++ii) {
            parts.push_back(expr(largs[ii], 0));
            if (ii + 1 < largs.size()) parts.push_back("\"\"");
          }
          if (parts.empty()) {
            emitLine("PRINT");
          } else if (parts.size() == 1) {
            emitLine("PRINT " + parts[0]);
          } else {
            emitLine("PRINT " + joinLines(parts, " ; "));
          }
        }
        return;
      }
      if (isProcessExit(e)) {
        if (!isIroh_) {
          emitLine("END");
          return;
        }
        stubStmt("process.exit (ending the program) has no equivalent in "
                 "IrohScript — IrohScript has no program-end primitive",
                 "CallExpression");
        return;
      }
      if (!isIroh_) {
        Lifted lifted = liftCalls(node);
        emitLifts(lifted.lifts);
        stmtExpr(jGet(lifted.node, "expression"));
        return;
      }
      stmtExpr(e);
      return;
    }
    if (t == "IfStatement") {
      counts_.conditionals += 1;
      const Json& test = jGet(node, "test");
      const Json& cons = jGet(node, "consequent");
      const Json& alt = jGet(node, "alternate");
      if (isIroh_) {
        emitLine("IF " + expr(test, 0));
        emitBody(cons);
        if (!alt.is_null()) {
          emitLine("ELSE");
          if (jType(alt) == "BlockStatement") {
            emitBody(alt);
          } else {
            stmt(alt);
          }
        }
        emitLine("END IF");
        return;
      }
      LiftedExpr lifted = liftExpr(test);
      emitLifts(lifted.lifts);
      std::optional<std::string> thenStr = inlineBranch(cons);
      std::optional<std::string> elseStr;
      if (!alt.is_null()) elseStr = inlineBranch(alt);
      if (!thenStr || (!alt.is_null() && !elseStr)) {
        stubStmt("an IF branch that cannot be written on one BASIC line "
                 "(a loop, a return, a call, or a GOTO) is not in the v1 "
                 "scope",
                 "IfStatement");
        return;
      }
      std::string line = "IF " + expr(lifted.expr, 0) + " THEN " + *thenStr;
      if (elseStr) line += " ELSE " + *elseStr;
      emitLine(line);
      return;
    }
    if (t == "ForStatement") {
      const Json& init = jGet(node, "init");
      const Json& body = jGet(node, "body");
      if (isIroh_) {
        counts_.loops += 1;
        if (!init.is_null()) {
          if (jType(init) == "VariableDeclaration") {
            noteOnce("for-loop-scope",
                     "a for-loop's init variable stays in scope after the "
                     "loop (IrohScript scope is flat, the same "
                     "simplification the BASIC leg makes)");
            stmt(init);
          } else {
            Json wrap;
            wrap.value = Json::Object{
                {"type", mkJsonString("ExpressionStatement")},
                {"expression", init}};
            stmt(wrap);
          }
        }
        const Json& test = jGet(node, "test");
        emitLine("LOOP " + (test.is_null() ? std::string("True")
                                           : expr(test, 0)));
        emitBodyWrapped(body);
        indentLevel_ += 1;
        const Json& upd = jGet(node, "update");
        if (!upd.is_null()) {
          Json wrap;
          wrap.value = Json::Object{
              {"type", mkJsonString("ExpressionStatement")},
              {"expression", upd}};
          stmt(wrap);
        }
        indentLevel_ -= 1;
        emitLine("END LOOP");
        return;
      }
      std::optional<ForPat> pat = forLoopPattern(node);
      if (!pat) {
        stubStmt("only a classic numeric for-loop translates to BASIC "
                 "FOR/NEXT",
                 "ForStatement");
        return;
      }
      counts_.loops += 1;
      Json startNode = pat->start;
      Json endNode = pat->end;
      LiftedExpr ls = liftExpr(startNode);
      emitLifts(ls.lifts);
      startNode = ls.expr;
      LiftedExpr le = liftExpr(endNode);
      emitLifts(le.lifts);
      endNode = le.expr;
      std::string endText;
      if (pat->op == "<") {
        endText = simpleExprText(endNode) + " - 1";
      } else if (pat->op == "<=") {
        endText = expr(endNode, 0);
      } else if (pat->op == ">") {
        endText = simpleExprText(endNode) + " + 1";
      } else {
        endText = expr(endNode, 0);
      }
      std::string stepText =
          pat->step == 1 ? "" : " STEP " + jsNumToString(pat->step);
      emitLine("FOR " + pat->name + " = " + expr(startNode, 0) + " TO " +
               endText + stepText);
      emitBody(body);
      emitLine("NEXT " + pat->name);
      return;
    }
    if (t == "WhileStatement") {
      const Json& test = jGet(node, "test");
      const Json& body = jGet(node, "body");
      if (isIroh_) {
        counts_.loops += 1;
        emitLine("LOOP " + expr(test, 0));
        emitBodyWrapped(body);
        emitLine("END LOOP");
        return;
      }
      if (hasPlainCall(test)) {
        stubStmt("a call inside a while condition is not in the v1 scope: "
                 "the WHILE line is re-tested every pass, so the call "
                 "cannot be hoisted to a GOSUB before the loop — move it "
                 "into the body",
                 "WhileStatement");
        return;
      }
      counts_.loops += 1;
      emitLine("WHILE " + expr(test, 0));
      emitBodyWrapped(body);
      emitLine("WEND");
      return;
    }
    if (t == "DoWhileStatement") {
      std::string flag = mintDoWhileFlag();
      const Json& body = jGet(node, "body");
      const Json& test = jGet(node, "test");
      if (isIroh_) {
        counts_.loops += 1;
        emitLine("LET " + flag + " : Bool = TRUE");
        emitLine("LOOP " + flag);
        emitBodyWrapped(body);
        emitLine(flag + " = " + expr(test, 0));
        emitLine("END LOOP");
        return;
      }
      if (hasPlainCall(test)) {
        stubStmt("a call inside a do-while condition is not in the v1 "
                 "scope: the flag is re-tested every pass through the "
                 "WHILE, so the call cannot be hoisted to a GOSUB — move "
                 "it into the body",
                 "DoWhileStatement");
        return;
      }
      counts_.loops += 1;
      emitLine("LET " + flag + " = -1");
      emitLine("WHILE " + flag);
      emitBodyWrapped(body);
      emitLine("LET " + flag + " = " + expr(test, 0));
      emitLine("WEND");
      return;
    }
    if (t == "ForOfStatement") {
      stmtForOf(node);
      return;
    }
    if (t == "ClassDeclaration" || t == "LabeledStatement") {
      stubStmt(t + " is not in the v1 scope", t);
      return;
    }
    stubStmt("statement " + t + " is not in the v1 scope", t);
  }

  void stmtForOf(const Json& node) {
    const Json& left = jGet(node, "left");
    const Json& right = jGet(node, "right");
    const Json& bodyNode = jGet(node, "body");
    std::string declName;
    bool isDecl = false;
    std::string declKind = "let";
    bool hasDeclName = false;
    if (jType(left) == "VariableDeclaration") {
      isDecl = true;
      declKind = jHas(left, "kind") ? jStr(left, "kind") : "let";
      const std::vector<Json>& decls = jArr(left, "declarations");
      if (decls.size() == 1 && jType(jGet(decls[0], "id")) == "Identifier") {
        declName = jStr(jGet(decls[0], "id"), "name");
        hasDeclName = true;
      }
    } else if (jType(left) == "Identifier") {
      declName = jStr(left, "name");
      hasDeclName = true;
    }
    if (!hasDeclName) {
      stubStmt("a for-of target that is not a simple variable is not in "
               "the v1 scope",
               "ForOfStatement");
      return;
    }
    std::vector<Json> items;
    bool hasItems = false;
    bool fromArrayLiteral = false;
    if (jType(right) == "ArrayExpression") {
      fromArrayLiteral = true;
      hasItems = true;
      for (const Json& el : jArr(right, "elements")) {
        if (el.is_null()) {
          stubStmt(std::string("a hole in an array literal has no "
                               "equivalent in ") +
                       (isIroh_ ? "IrohScript" : "BASIC"),
                   "ForOfStatement");
          return;
        }
        items.push_back(el);
      }
    } else if (jType(right) == "Literal" &&
               jGet(right, "value").is_string()) {
      const std::string& s = jGet(right, "value").as_string();
      hasItems = true;
      // JS walks UTF-16 code units; the printable-ASCII gate below
      // keeps that identical to a byte walk for accepted strings.
      for (size_t ii = 0; ii < s.size(); ++ii) {
        unsigned char code = static_cast<unsigned char>(s[ii]);
        if (code < 32 || code > 126) {
          stubStmt("for-of over a string with non-printable-ASCII "
                   "characters is not in the v1 scope",
                   "ForOfStatement");
          return;
        }
        Json lit;
        lit.value = Json::Object{
            {"type", mkJsonString("Literal")},
            {"value", mkJsonString(std::string(1, s[ii]))}};
        items.push_back(lit);
      }
    }
    if (!hasItems) {
      if (jType(right) == "Identifier" && declared_.count(jStr(right, "name")) &&
          !isIroh_ && arrayLens_.count(jStr(right, "name")) &&
          arrayLens_[jStr(right, "name")] != 0) {
        counts_.loops += 1;
        noteOnce("forof-scope",
                 "a for-of's binding stays in scope after the loop and "
                 "holds its last value (flat scope, the same "
                 "simplification the for-loop desugaring makes)");
        std::string idxName = mintForOfName("idx");
        emitLine("FOR " + idxName + " = 0 TO " +
                 std::to_string(arrayLens_[jStr(right, "name")] - 1));
        emitLine("LET " + declName + " = " + jStr(right, "name") + "(" +
                 idxName + ")");
        emitBodyWrapped(bodyNode);
        emitLine("NEXT " + idxName);
        return;
      }
      stubStmt(std::string("for-of can only iterate an array literal "
                           "(inline, or a variable declared with one) or "
                           "a string literal in v1: ") +
                   (isIroh_
                        ? "IrohScript has no array type, so a runtime "
                          "iterable cannot be walked"
                        : "the bootstrap BASIC has no LEN at runtime, so "
                          "a runtime-sized iterable cannot be walked"),
               "ForOfStatement");
      return;
    }
    if (items.empty()) {
      counts_.loops += 1;
      return;
    }
    if (!isIroh_ && fromArrayLiteral) {
      std::string arrName = mintForOfName("arr");
      Json idNode;
      idNode.value = Json::Object{{"type", mkJsonString("Identifier")},
                                  {"name", mkJsonString(arrName)}};
      Json declarator;
      declarator.value = Json::Object{{"type", mkJsonString("VariableDeclarator")},
                                      {"id", idNode},
                                      {"init", right}};
      Json declStmt;
      declStmt.value = Json::Object{
          {"type", mkJsonString("VariableDeclaration")},
          {"kind", mkJsonString("let")},
          {"declarations", mkJsonArray({declarator})}};
      stmt(declStmt);
      counts_.loops += 1;
      noteOnce("forof-scope",
               "a for-of's binding stays in scope after the loop and "
               "holds its last value (flat scope, the same simplification "
               "the for-loop desugaring makes)");
      std::string idxName = mintForOfName("idx");
      emitLine("FOR " + idxName + " = 0 TO " +
               std::to_string(arrayLens_[arrName] - 1));
      emitLine("LET " + declName + " = " + arrName + "(" + idxName + ")");
      emitBodyWrapped(bodyNode);
      emitLine("NEXT " + idxName);
      return;
    }
    counts_.loops += 1;
    noteOnce("forof-scope",
             "a for-of's binding stays in scope after the loop and holds "
             "its last value (flat scope, the same simplification the "
             "for-loop desugaring makes)");
    if (isIroh_) {
      noteOnce("forof-unroll",
               "a for-of over a literal was unrolled into one pass per "
               "item (the language has no array type), so the translated "
               "program holds no loop");
      if (declKind == "const") {
        noteOnce("forof-const",
                 "a per-pass const binding is emulated with a flat "
                 "declaration plus re-assignments (a const rebinding has "
                 "no flat-scope encoding); assigning it inside the body "
                 "was a TypeError in the source anyway");
      }
    }
    for (size_t ii = 0; ii < items.size(); ++ii) {
      if (isIroh_ && ii == 0 && isDecl && !declared_.count(declName)) {
        Json idNode;
        idNode.value = Json::Object{{"type", mkJsonString("Identifier")},
                                    {"name", mkJsonString(declName)}};
        Json declarator;
        declarator.value = Json::Object{
            {"type", mkJsonString("VariableDeclarator")},
            {"id", idNode},
            {"init", items[ii]}};
        Json declStmt;
        declStmt.value = Json::Object{
            {"type", mkJsonString("VariableDeclaration")},
            {"kind", mkJsonString("let")},
            {"declarations", mkJsonArray({declarator})}};
        stmt(declStmt);
      } else {
        emitLine(declName + " = " + expr(items[ii], 0));
      }
      emitBodyWrapped(bodyNode);
    }
  }

  void stmtExpr(const Json& e) {
    std::string t = jType(e);
    if (t == "AssignmentExpression") {
      const Json& target = jGet(e, "left");
      std::string tt = jType(target);
      if (tt != "Identifier" && tt != "MemberExpression") {
        stubStmt("assignment to a non-identifier target is not in the v1 "
                 "scope",
                 "AssignmentExpression");
        return;
      }
      std::string name = tt == "Identifier" ? jStr(target, "name")
                                            : expr(target, 0);
      Json right = jGet(e, "right");
      if (!isIroh_) {
        LiftedExpr lifted = liftExpr(right);
        emitLifts(lifted.lifts);
        right = lifted.expr;
      }
      std::string op = jStr(e, "operator");
      if (op == "=") {
        if (isIroh_ && !declared_.count(name) && tt == "Identifier") {
          std::optional<std::string> ann = irohTypeOf(right);
          emitLine("LET " + name + (ann ? " : " + *ann : "") + " = " +
                   expr(right, 0));
          declared_.insert(name);
        } else {
          emitLine(name + " = " + expr(right, 0));
        }
        if (tt == "Identifier") arrayLens_.erase(jStr(target, "name"));
        return;
      }
      std::string bop;
      if (op == "+=") bop = "+";
      else if (op == "-=") bop = "-";
      else if (op == "*=") bop = "*";
      else if (op == "/=") bop = "/";
      else if (op == "%=") bop = "%";
      if (bop.empty()) {
        stubStmt("assignment operator " + op + " is not in the v1 scope",
                 "AssignmentExpression");
        return;
      }
      if (bop == "%") {
        assumeOnce("js-mod",
                   "JavaScript % truncates toward zero; " +
                       std::string(isIroh_ ? "IrohScript" : "BASIC") +
                       " % floors (Python-style); results differ when the "
                       "left operand is negative",
                   "IrohScript/BASIC % is Python-style floored modulo "
                   "(bootstrap interpreter, basic.py); JavaScript % "
                   "truncates toward zero");
      }
      emitLine(name + " = " + name + " " + bop + " " + expr(right, 0));
      return;
    }
    if (t == "UpdateExpression" &&
        jType(jGet(e, "argument")) == "Identifier") {
      std::string name = jStr(jGet(e, "argument"), "name");
      std::string delta = jStr(e, "operator") == "++" ? "1" : "-1";
      emitLine(name + " = " + name + " + " + delta);
      return;
    }
    if (t == "CallExpression") {
      emitLine(expr(e, 0));
      return;
    }
    stubStmt("expression statement " + t + " is not in the v1 scope", t);
  }

  std::string target_;
  bool isIroh_;
  Report& report_;
  const TraceEnv& env_;
  const TypeHints* hints_;
  std::vector<std::string> lines_;
  long indentLevel_ = 0;
  JsCounts counts_;
  std::set<std::string> declared_;
  std::map<std::string, long> arrayLens_;
  std::set<std::string> noted_;
  std::map<std::string, std::string> ctxVars_;
  long doWhileFlagCounter_ = 0;
  long forOfCounter_ = 0;
  std::set<std::string> programNames_;
  std::vector<Sub> subroutines_;
  std::map<std::string, long> subLines_;
  long subLineBase_ = 1000;
  bool hasCurrentSub_ = false;
  std::string currentSub_;
};

inline Result translate_from_js_iroh(const std::string& code,
                                      const std::string& to,
                                      const JsOptions& options) {
  Report report;
  report.from = "javascript";
  report.to = to;
  report.staticOnly = false;
  JsFront front = runJsFront(code, options, report);
  IrohJsEmitter emitter(to, report, front.env,
                        options.hasTypes ? &options.types : nullptr);
  IrohJsEmitter::Out out = emitter.run(front.helper.ast);
  finishJsOut(report, front.helper.ast, front.env, out.counts, to, options,
              out.text);
  return {out.text, report};
}

}  // namespace detail

inline Result translate_js_to_python(const std::string& code,
                                     const JsOptions& options = JsOptions()) {
  return detail::translate_from_js(code, "python", options);
}

inline Result translate_js_to_cpp(const std::string& code,
                                  const JsOptions& options = JsOptions()) {
  return detail::translate_from_js(code, "cpp", options);
}

inline Result translate_js_to_irohscript(
    const std::string& code, const JsOptions& options = JsOptions()) {
  return detail::translate_from_js_iroh(code, "irohscript", options);
}

inline Result translate_js_to_basic(
    const std::string& code, const JsOptions& options = JsOptions()) {
  return detail::translate_from_js_iroh(code, "basic", options);
}

}  // namespace translate
}  // namespace iroh
