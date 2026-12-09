// IrohRedux translator — C++ port, slice 3: the IrohScript ->
// JavaScript and BASIC -> JavaScript legs of src/translate.js
// (static-only), including the shared Python bridge from
// src/irohscript-bridge.js.
//
// The JS implementation is the reference. This header ports
// runIrohscriptPython + IROHSCRIPT_AST_HELPER (bridge) and
// BASIC_AST_HELPER + makeIrohAstJSEmitter + makeBasicJSEmitter +
// translateFromIrohscript / translateFromBasic + finishSourceLeg
// (src/translate.js lines ~3801-4826) behaviour-for-behaviour:
//
//   * The ASTs come from the bootstrap itself: the same embedded
//     stdlib-only Python helpers the JS side uses are run as
//     subprocesses (python3 -c <helper> <irohscript-home>, source
//     on stdin, AST JSON on stdout) and parsed with iroh.hpp's
//     Json. No hand-rolled IrohScript or BASIC parser, exactly as
//     in JS.
//   * Candidate homes resolve in the JS order: the explicit
//     option, $IROHSCRIPT_HOME, <cwd>/irohscript, <cwd>. A
//     candidate whose import fails (ModuleNotFoundError) is
//     skipped; any other failure throws with the JS message shape
//     ("Iroh.translate: <what> failed: <last stderr line>").
//   * The emitters are literal ports, amendments A4/A7-A13
//     included (conditional LOOP -> while, WHILE/WEND pairing,
//     the pc-dispatch GOTO machine, the flat program-wide BASIC
//     namespace hoists, the print-parity pack).

#pragma once

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "iroh.hpp"
#include "iroh_translate.hpp"

namespace iroh {
namespace translate {

// Options for the source legs that ride the Python bridge.
struct BridgeOptions {
  std::string irohscriptHome;  // empty: not provided
};

namespace detail {

// ------------------------------------------------------------------
// JSON.stringify for an arbitrary Json value (compact, object keys
// in insertion order, as in JS). Used by the IrohScript emitter's
// Literal fallback branch.
// ------------------------------------------------------------------

inline std::string stringifyJson(const Json& v) {
  if (v.is_null()) return "null";
  if (v.is_bool()) return v.as_bool() ? "true" : "false";
  if (v.is_number()) return jsNumberToString(v.as_number());
  if (v.is_string()) return jsonString(v.as_string());
  if (v.is_array()) {
    std::string out = "[";
    bool first = true;
    for (const Json& e : v.as_array()) {
      if (!first) out += ",";
      first = false;
      out += stringifyJson(e);
    }
    out += "]";
    return out;
  }
  std::string out = "{";
  bool first = true;
  for (const auto& kv : v.as_object()) {
    if (!first) out += ",";
    first = false;
    out += jsonString(kv.first);
    out += ":";
    out += stringifyJson(kv.second);
  }
  out += "}";
  return out;
}

// ------------------------------------------------------------------
// Subprocess capture: run argv with `input` on stdin, collect
// stdout / stderr / exit status. Spawn failure is reported via a
// CLOEXEC pipe, mirroring runPythonAst in iroh_translate_py.hpp.
// ------------------------------------------------------------------

struct CaptureResult {
  int spawnErrno = 0;  // 0: spawned
  int exitCode = -1;   // valid when spawned and the child exited
  bool signaled = false;
  std::string out;
  std::string err;
};

inline std::string readFdAll(int fd) {
  std::string out;
  char buf[8192];
  ssize_t n;
  while ((n = ::read(fd, buf, sizeof(buf))) > 0) {
    out.append(buf, static_cast<size_t>(n));
  }
  return out;
}

inline CaptureResult runCapture(const std::vector<std::string>& argv,
                                const std::string& input) {
  static const bool kSigpipeIgnored = [] {
    std::signal(SIGPIPE, SIG_IGN);
    return true;
  }();
  (void)kSigpipeIgnored;

  CaptureResult res;
  int inPipe[2], outPipe[2], errPipe[2], execPipe[2];
  if (::pipe(inPipe) != 0 || ::pipe(outPipe) != 0 || ::pipe(errPipe) != 0 ||
      ::pipe(execPipe) != 0) {
    res.spawnErrno = errno;
    return res;
  }
  ::fcntl(execPipe[1], F_SETFD, FD_CLOEXEC);

  pid_t pid = ::fork();
  if (pid < 0) {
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
  // Parent.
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
    res.spawnErrno = childErr;
    return res;
  }
  // The helpers read stdin to EOF before writing anything, so
  // writing in full and then reading cannot deadlock.
  size_t off = 0;
  while (off < input.size()) {
    ssize_t w = ::write(inPipe[1], input.data() + off, input.size() - off);
    if (w <= 0) break;
    off += static_cast<size_t>(w);
  }
  ::close(inPipe[1]);
  res.out = readFdAll(outPipe[0]);
  ::close(outPipe[0]);
  res.err = readFdAll(errPipe[0]);
  ::close(errPipe[0]);
  int status = 0;
  ::waitpid(pid, &status, 0);
  if (WIFEXITED(status)) {
    res.exitCode = WEXITSTATUS(status);
  } else {
    res.signaled = true;
  }
  return res;
}

// JS: the last line of `text` whose trim() is non-empty; "" if none.
inline std::string lastNonBlankLine(const std::string& text) {
  std::string last;
  size_t pos = 0;
  while (pos <= text.size()) {
    size_t nl = text.find('\n', pos);
    std::string line = text.substr(
        pos, nl == std::string::npos ? std::string::npos : nl - pos);
    bool blank = true;
    for (char c : line) {
      if (c != ' ' && c != '\t' && c != '\r' && c != '\f' && c != '\v') {
        blank = false;
        break;
      }
    }
    if (!blank) last = line;
    if (nl == std::string::npos) break;
    pos = nl + 1;
  }
  return last;
}

// ------------------------------------------------------------------
// The embedded Python helpers, verbatim (the JS arrays joined with
// "\n"): IROHSCRIPT_AST_HELPER from src/irohscript-bridge.js and
// BASIC_AST_HELPER from src/translate.js.
// ------------------------------------------------------------------

inline const char* irohscriptAstHelper() {
  return "import json, sys\n"
         "sys.path.insert(0, sys.argv[1])\n"
         "from src.compiler import IrohCompiler\n"
         "from src.ast_nodes import ast_with_conds\n"
         "src = sys.stdin.read()\n"
         "try:\n"
         "    result = IrohCompiler().compile(src)\n"
         "except Exception as exc:\n"
         "    sys.stderr.write('CompileError: %s\\n' % (exc,))\n"
         "    sys.exit(1)\n"
         "for w in result.warnings:\n"
         "    sys.stderr.write('warning: %s\\n' % (w,))\n"
         "sys.stdout.write(json.dumps(ast_with_conds(result.ast)))";
}

inline const char* basicAstHelper() {
  return "import json, sys\n"
         "sys.path.insert(0, sys.argv[1] + '/src')\n"
         "from basic import parse_program\n"
         "def conv(v):\n"
         "    if isinstance(v, tuple):\n"
         "        return [conv(x) for x in v]\n"
         "    if isinstance(v, list):\n"
         "        return [conv(x) for x in v]\n"
         "    return v\n"
         "src = sys.stdin.read()\n"
         "try:\n"
         "    prog = parse_program(src)\n"
         "except Exception as exc:\n"
         "    sys.stderr.write('BasicError: %s\\n' % (exc,))\n"
         "    sys.exit(1)\n"
         "sys.stdout.write(json.dumps(conv(prog)))";
}

// JS irohscriptHomeCandidates: the option, $IROHSCRIPT_HOME,
// <cwd>/irohscript, <cwd> — deduplicated, empties skipped.
inline std::vector<std::string> irohscriptHomeCandidates(
    const BridgeOptions& options) {
  std::vector<std::string> out;
  auto push = [&out](const std::string& h) {
    if (h.empty()) return;
    for (const std::string& e : out) {
      if (e == h) return;
    }
    out.push_back(h);
  };
  push(options.irohscriptHome);
  const char* env = std::getenv("IROHSCRIPT_HOME");
  if (env) push(env);
  char cwdBuf[4096];
  if (::getcwd(cwdBuf, sizeof(cwdBuf))) {
    push(std::string(cwdBuf) + "/irohscript");
    push(cwdBuf);
  }
  return out;
}

// JS runIrohscriptPython: try each candidate home until one
// resolves the import; a compile/parse failure inside the helper
// is the real error and throws immediately.
inline Json runIrohscriptPython(const std::string& code,
                                const BridgeOptions& options,
                                const char* helper, const std::string& what) {
  std::vector<std::string> candidates = irohscriptHomeCandidates(options);
  for (const std::string& home : candidates) {
    CaptureResult r =
        runCapture({"python3", "-c", helper, home}, code);
    if (r.spawnErrno != 0) {
      if (r.spawnErrno == ENOENT) {
        throw std::runtime_error(
            "Iroh.translate: python3 was not found on PATH (needed to parse " +
            what + " source)");
      }
      throw std::runtime_error("Iroh.translate: " + what +
                               " failed: " + std::strerror(r.spawnErrno));
    }
    if (r.signaled || r.exitCode != 0) {
      if (r.err.find("ModuleNotFoundError") != std::string::npos ||
          r.err.find("No module named") != std::string::npos) {
        continue;
      }
      std::string last = lastNonBlankLine(r.err);
      if (last.empty()) {
        last = "python3 exited with status " + std::to_string(r.exitCode);
      }
      throw std::runtime_error("Iroh.translate: " + what + " failed: " + last);
    }
    return iroh::detail::JsonParser(r.out).parse();
  }
  throw std::runtime_error(
      "Iroh.translate: IrohScript sources not found (looked for "
      "irohscript/src/compiler.py) \xe2\x80\x94 run from the IrohRedux "
      "checkout, set IROHSCRIPT_HOME, or pass { irohscriptHome }");
}

// ------------------------------------------------------------------
// AST access helpers for the two emitters. An absent field reads
// as a null Json, mirroring the JS emitters' truthiness checks.
// ------------------------------------------------------------------

inline const Json& ihField(const Json& n, const char* key) {
  return n[key];
}

inline std::string ihStr(const Json& n, const char* key) {
  const Json& v = n[key];
  return v.is_string() ? v.as_string() : std::string();
}

inline bool ihHas(const Json& v) { return !v.is_null(); }

inline const Json::Array& ihArr(const Json& n, const char* key) {
  static const Json::Array kEmpty;
  const Json& v = n[key];
  return v.is_array() ? v.as_array() : kEmpty;
}

// BASIC tuples are JSON arrays; element i reads as a null Json
// when out of range.
inline const Json& ihAt(const Json& n, size_t i) {
  static const Json kNull;
  if (!n.is_array() || i >= n.as_array().size()) return kNull;
  return n.as_array()[i];
}

inline std::string ihTag(const Json& n) {
  const Json& t = ihAt(n, 0);
  return t.is_string() ? t.as_string() : std::string();
}

inline long long ihLineNum(const Json& v) {
  return v.is_number() ? static_cast<long long>(v.as_number()) : 0;
}

// ------------------------------------------------------------------
// finishSourceLeg (shared report tail for the static-only source
// legs), with the counts both emitters collect.
// ------------------------------------------------------------------

struct LegCounts {
  long functions = 0;
  long variables = 0;
  long loops = 0;
  long conditionals = 0;
  long outputs = 0;
};

inline void finishSourceLeg(Report& report, const LegCounts& c) {
  if (c.functions > 0) {
    report.clean.push_back(
        {"functions", c.functions, "function declarations translated"});
  }
  if (c.variables > 0) {
    report.clean.push_back(
        {"variables", c.variables, "variable declarations translated"});
  }
  if (c.loops > 0) {
    report.clean.push_back({"loops", c.loops, "loops translated"});
  }
  if (c.conditionals > 0) {
    report.clean.push_back(
        {"conditionals", c.conditionals, "if statements translated"});
  }
  if (c.outputs > 0) {
    report.clean.push_back(
        {"console-output", c.outputs, "print statements translated"});
  }
}

// Default value for an IrohScript type; "" with `known` false
// means "a constructor call" (JS null).
inline std::string irohTypeDefault(const std::string& typeName, bool& known) {
  known = true;
  if (typeName == "Int" || typeName == "Float") return "0";
  if (typeName == "String") return "\"\"";
  if (typeName == "Bool") return "false";
  if (typeName.rfind("Vector", 0) == 0) return "[]";
  known = false;
  return "";
}

// ------------------------------------------------------------------
// IrohScript AST (JSON, node-tagged) -> JavaScript.
// Port of makeIrohAstJSEmitter.
// ------------------------------------------------------------------

class IrohAstJSEmitter {
 public:
  explicit IrohAstJSEmitter(Report& report) : report_(report) {}

  struct Out {
    std::string text;
    LegCounts counts;
  };

  Out run(const Json& ast) {
    const Json::Array& stmts = ihArr(ast, "statements");
    std::vector<const Json*> fns;
    std::vector<const Json*> rest;
    for (const Json& s : stmts) {
      if (ihStr(s, "node") == "FunctionDef") {
        fns.push_back(&s);
      } else {
        rest.push_back(&s);
      }
    }
    for (const Json* s : fns) stmt(*s);
    if (!fns.empty() && !rest.empty()) lines_.push_back("");
    for (const Json* s : rest) stmt(*s);
    std::vector<std::string> header;
    if (needsPymod_) {
      header.push_back(
          "function __iroh_pymod(a, b) { return ((a % b) + b) % b; }");
      header.push_back("");
    }
    if (needsAction_) {
      header.push_back("var __iroh_actions = [];");
      header.push_back(
          "function __iroh_action(v) { __iroh_actions.push(v); "
          "console.log(v); }");
      header.push_back("");
    }
    if (needsIntent_) {
      header.push_back("var __iroh_intents = [];");
      header.push_back(
          "function __iroh_intent(v) { __iroh_intents.push(v); }");
      header.push_back("");
    }
    // header.concat(lines).join("\n") + "\n"
    std::vector<std::string> all = header;
    all.insert(all.end(), lines_.begin(), lines_.end());
    std::string text;
    for (size_t i = 0; i < all.size(); ++i) {
      if (i > 0) text += "\n";
      text += all[i];
    }
    text += "\n";
    return {text, counts_};
  }

 private:
  std::string indentStr() const {
    std::string out;
    for (long i = 0; i < indentLevel_; ++i) out += "  ";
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
  void stubStmt(const std::string& detail, const std::string& construct) {
    markUnsupported(report_, construct, detail);
    emitLine("throw new Error(" + jsonString("IrohRedux: " + detail) + ");");
  }

  static int binPrec(const std::string& op) {
    if (op == "OR") return 1;
    if (op == "AND") return 2;
    if (op == "EQ" || op == "NEQ" || op == "LT" || op == "LE" ||
        op == "GT" || op == "GE") {
      return 3;
    }
    if (op == "ADD" || op == "SUB") return 4;
    if (op == "MUL" || op == "DIV" || op == "MOD") return 5;
    return 1;  // BIN_PREC[op] || 1
  }

  int exprPrec(const Json& node) {
    if (!node.is_object()) return 7;
    std::string t = ihStr(node, "node");
    if (t == "BinOp") return binPrec(ihStr(node, "op"));
    if (t == "UnaryOp") return 6;
    return 7;
  }

  std::string expr(const Json& node, int parentPrec) {
    if (!node.is_object()) return "undefined";
    int prec = exprPrec(node);
    std::string t = ihStr(node, "node");
    std::string out;
    if (t == "Literal") {
      const Json& v = ihField(node, "value");
      if (v.is_string()) {
        out = jsonString(v.as_string());
      } else if (v.is_number()) {
        out = jsNumberToString(v.as_number());
      } else if (v.is_bool()) {
        out = v.as_bool() ? "true" : "false";
      } else if (v.is_null()) {
        out = "null";
      } else {
        out = stringifyJson(v);
      }
    } else if (t == "Name") {
      out = ihStr(node, "name");
    } else if (t == "BinOp") {
      std::string op = ihStr(node, "op");
      if (op == "MOD") {
        needsPymod_ = true;
        out = "__iroh_pymod(" + expr(ihField(node, "left"), 7) + ", " +
              expr(ihField(node, "right"), 7) + ")";
      } else {
        std::string jsOp = op;
        if (op == "ADD") jsOp = "+";
        else if (op == "SUB") jsOp = "-";
        else if (op == "MUL") jsOp = "*";
        else if (op == "DIV") jsOp = "/";
        else if (op == "EQ") jsOp = "===";
        else if (op == "NEQ") jsOp = "!==";
        else if (op == "LT") jsOp = "<";
        else if (op == "LE") jsOp = "<=";
        else if (op == "GT") jsOp = ">";
        else if (op == "GE") jsOp = ">=";
        else if (op == "AND") jsOp = "&&";
        else if (op == "OR") jsOp = "||";
        out = expr(ihField(node, "left"), prec) + " " + jsOp + " " +
              expr(ihField(node, "right"), prec + 1);
      }
    } else if (t == "UnaryOp") {
      out = (ihStr(node, "op") == "NOT" ? "!" : "-") +
            expr(ihField(node, "operand"), 6);
    } else if (t == "Call") {
      std::string args;
      bool first = true;
      for (const Json& a : ihArr(node, "args")) {
        if (!first) args += ", ";
        first = false;
        args += expr(a, 0);
      }
      out = expr(ihField(node, "callee"), 7) + "(" + args + ")";
    } else if (t == "MemberAccess") {
      out = expr(ihField(node, "object"), 7) + "." + ihStr(node, "member");
    } else {
      std::string label = t.empty() ? "?" : t;
      markUnsupported(report_, t.empty() ? "expression" : t,
                      "expression node '" + label + "' is not in the v1 scope");
      out = "(function() { throw new Error(" +
            jsonString("IrohRedux: expression '" + label +
                       "' is not in the v1 scope") +
            "); })()";
    }
    if (prec < parentPrec) return "(" + out + ")";
    return out;
  }

  void emitBlock(const Json::Array& stmts) {
    indentLevel_ += 1;
    for (const Json& s : stmts) stmt(s);
    indentLevel_ -= 1;
  }

  void stmt(const Json& node) {
    if (!node.is_object()) return;
    std::string t = ihStr(node, "node");
    if (t.empty()) return;
    if (t == "Let" || t == "Const") {
      counts_.variables += 1;
      std::string kw = t == "Const" ? "const " : "let ";
      const Json& value = ihField(node, "value");
      if (value.is_null()) {
        const Json& type = ihField(node, "type");
        if (type.is_string()) {
          bool known = false;
          std::string dflt = irohTypeDefault(type.as_string(), known);
          if (known) {
            emitLine(kw + ihStr(node, "name") + " = " + dflt + ";");
            return;
          }
          emitLine(kw + ihStr(node, "name") + " = " + type.as_string() + "();");
          return;
        }
        emitLine(kw + ihStr(node, "name") + ";");
        return;
      }
      emitLine(kw + ihStr(node, "name") + " = " + expr(value, 0) + ";");
      return;
    }
    if (t == "Assign") {
      emitLine(expr(ihField(node, "target"), 0) + " = " +
               expr(ihField(node, "value"), 0) + ";");
      return;
    }
    if (t == "Print") {
      counts_.outputs += 1;
      emitLine("console.log(" + expr(ihField(node, "value"), 0) + ");");
      return;
    }
    if (t == "Action") {
      needsAction_ = true;
      emitLine("__iroh_action(" + expr(ihField(node, "value"), 0) + ");");
      return;
    }
    if (t == "If") {
      counts_.conditionals += 1;
      emitLine("if (" + expr(ihField(node, "cond"), 0) + ") {");
      emitBlock(ihArr(node, "then"));
      const Json::Array& els = ihArr(node, "else");
      if (!els.empty()) {
        emitLine("} else {");
        emitBlock(els);
      }
      emitLine("}");
      return;
    }
    if (t == "Conditional") {
      counts_.conditionals += 1;
      needsAction_ = true;
      emitLine("if (" + expr(ihField(node, "condition"), 0) + ") {");
      indentLevel_ += 1;
      emitLine("__iroh_action(" + expr(ihField(node, "action"), 0) + ");");
      indentLevel_ -= 1;
      emitLine("}");
      return;
    }
    if (t == "Loop") {
      if (ihField(node, "cond").is_null()) {
        stubStmt(
            "the legacy bare IrohScript LOOP has no exit rule (Amendment "
            "A1 kept it a run-time error), so it cannot translate; the "
            "conditional LOOP <Bool-expr> form can",
            "Loop");
        return;
      }
      counts_.loops += 1;
      emitLine("while (" + expr(ihField(node, "cond"), 0) + ") {");
      emitBlock(ihArr(node, "body"));
      emitLine("}");
      return;
    }
    if (t == "FunctionDef") {
      counts_.functions += 1;
      std::string params;
      bool first = true;
      for (const Json& p : ihArr(node, "params")) {
        if (!first) params += ", ";
        first = false;
        params += ihStr(p, "name");
      }
      emitLine("function " + ihStr(node, "name") + "(" + params + ") {");
      emitBlock(ihArr(node, "body"));
      emitLine("}");
      return;
    }
    if (t == "Return") {
      const Json& v = ihField(node, "value");
      emitLine(v.is_null() ? "return;" : "return " + expr(v, 0) + ";");
      return;
    }
    if (t == "StructDef") {
      std::string fields;
      bool first = true;
      for (const Json& f : ihArr(node, "fields")) {
        if (!first) fields += ", ";
        first = false;
        bool known = false;
        std::string dflt = irohTypeDefault(ihStr(f, "type"), known);
        fields += ihStr(f, "name") + ": " +
                  (known ? dflt : ihStr(f, "type") + "()");
      }
      emitLine("function " + ihStr(node, "name") + "() { return { " + fields +
               " }; }");
      return;
    }
    if (t == "EnumDef") {
      std::string members;
      bool first = true;
      for (const Json& m : ihArr(node, "members")) {
        if (!first) members += ", ";
        first = false;
        std::string name = m.is_string() ? m.as_string() : "";
        members += name + ": " + jsonString(name);
      }
      emitLine("var " + ihStr(node, "name") + " = { " + members + " };");
      return;
    }
    if (t == "Import") {
      std::string name = ihStr(node, "name");
      noteOnce("import-" + name,
               "IMPORT '" + name +
                   "' has no runtime effect (namespaces are runtime "
                   "extensions); the import was dropped.");
      return;
    }
    if (t == "Intent") {
      needsIntent_ = true;
      emitLine("__iroh_intent(" + expr(ihField(node, "value"), 0) + ");");
      return;
    }
    if (t == "Call") {
      emitLine(expr(node, 0) + ";");
      return;
    }
    stubStmt("statement node '" + t + "' is not in the v1 scope", t);
  }

  Report& report_;
  std::vector<std::string> lines_;
  long indentLevel_ = 0;
  bool needsPymod_ = false;
  bool needsAction_ = false;
  bool needsIntent_ = false;
  LegCounts counts_;
  std::set<std::string> noted_;
};

// ------------------------------------------------------------------
// BASIC parse tree (JSON lists, from basic.py) -> JavaScript.
// Port of makeBasicJSEmitter.
// ------------------------------------------------------------------

struct BasicSlot {
  Json stmt;
  long long line = 0;
  bool hasLine = false;
};

struct BasicRange {
  long start = 0;
  long end = 0;
};

struct GotoTargetInfo {
  long long slot = -1;
  bool ok = false;
  std::string reason;
};

struct GotoPlan {
  std::map<long long, GotoTargetInfo> byTarget;
  std::vector<long long> caseStarts;
  std::vector<std::string> decls;
  bool hasDeclSpliceAt = false;
  size_t declSpliceAt = 0;
};

class BasicJSEmitter {
 public:
  explicit BasicJSEmitter(Report& report) : report_(report) {}

  struct Out {
    std::string text;
    LegCounts counts;
  };

  Out run(const Json& prog) {
    std::vector<BasicSlot> flat;
    std::map<long long, long> lineMap;
    if (prog.is_array()) {
      for (const Json& entry : prog.as_array()) {
        const Json& lineNo = ihAt(entry, 0);
        bool hasLine = lineNo.is_number();
        long long line = hasLine ? ihLineNum(lineNo) : 0;
        const Json& stmts = ihAt(entry, 2);
        if (hasLine && !lineMap.count(line)) {
          lineMap[line] = static_cast<long>(flat.size());
        }
        if (stmts.is_array()) {
          for (const Json& st : stmts.as_array()) {
            flat.push_back({st, line, hasLine});
          }
        }
      }
    }
    std::map<long long, BasicRange> subRanges;
    std::vector<long long> gosubTargets;
    for (const BasicSlot& s : flat) {
      if (ihTag(s.stmt) == "gosub") {
        long long target = ihLineNum(ihAt(s.stmt, 1));
        bool seen = false;
        for (long long t : gosubTargets) {
          if (t == target) seen = true;
        }
        if (!seen) gosubTargets.push_back(target);
      }
    }
    for (long long target : gosubTargets) {
      auto it = lineMap.find(target);
      if (it == lineMap.end()) continue;
      long start = it->second;
      long end = static_cast<long>(flat.size());
      for (long jj = start; jj < static_cast<long>(flat.size()); ++jj) {
        std::string k = ihTag(flat[static_cast<size_t>(jj)].stmt);
        if (k == "return") {
          end = jj + 1;
          break;
        }
        if (k == "end" || k == "stop") {
          end = jj;
          break;
        }
      }
      subRanges[target] = {start, end};
      counts_.functions += 1;
    }
    bool hasPlan = makeGotoPlan(flat, lineMap, subRanges);
    (void)hasPlan;
    for (long long target : gosubTargets) {
      auto it = subRanges.find(target);
      if (it == subRanges.end()) continue;
      emitLine("function __gosub_" + std::to_string(target) + "() {");
      indentLevel_ += 1;
      emitSeq(flat, it->second.start, it->second.end, subRanges, true, false);
      indentLevel_ -= 1;
      emitLine("}");
    }
    if (!gosubTargets.empty()) lines_.push_back("");
    subTargets_ = gosubTargets;
    if (gotoPlan_) {
      noteOnce("goto-dispatch",
               "the BASIC program uses GOTO: the mainline lowers to a "
               "program-counter dispatch machine (a __pcw while/switch on "
               "__pc); a jump into a loop body or a GOSUB subroutine, a "
               "GOTO inside a subroutine, and a GOTO to an undefined line "
               "stay loud stubs in the v1 scope");
      emitDispatch(flat, subRanges);
    } else {
      emitSeq(flat, 0, static_cast<long>(flat.size()), subRanges, false, true);
    }
    // Amendment A13: close every recorded line at END/STOP, or at
    // the very end when the program never ends explicitly.
    if (needsPending_) {
      for (size_t idx : logSites_) {
        lines_[idx] += " __basic_tail = false;";
      }
      for (size_t idx : exitSites_) {
        const std::string needle = "process.exit(0);";
        size_t pos = lines_[idx].find(needle);
        if (pos != std::string::npos) {
          lines_[idx].replace(
              pos, needle.size(),
              "if (__basic_tail) process.stdout.write(\"\\n\"); "
              "process.exit(0);");
        }
      }
      if (exitSites_.empty()) {
        lines_.push_back(
            "if (__basic_tail) process.stdout.write(\"\\n\");");
      }
    }
    // Amendment A8: hoist subroutine-declared names ahead of
    // everything as program-level vars.
    if (!progDecls_.empty()) {
      std::string joined;
      for (size_t i = 0; i < progDecls_.size(); ++i) {
        if (i > 0) joined += "\n";
        const std::string& n = progDecls_[i];
        joined += "var " + n + " = " +
                  (!n.empty() && n[n.size() - 1] == '$' ? "\"\"" : "0") + ";";
      }
      lines_.insert(lines_.begin(), "");
      lines_.insert(lines_.begin(), joined);
    }
    std::vector<std::string> header;
    if (needsPymod_) {
      header.push_back(
          "function __iroh_pymod(a, b) { return ((a % b) + b) % b; }");
      header.push_back("");
    }
    if (needsDim_) {
      header.push_back("function __basic_dim(sizes, fill) {");
      header.push_back("  if (sizes.length === 0) return fill;");
      header.push_back("  var arr = new Array(sizes[0] + 1);");
      header.push_back(
          "  for (var i = 0; i < arr.length; ++i) arr[i] = "
          "__basic_dim(sizes.slice(1), fill);");
      header.push_back("  return arr;");
      header.push_back("}");
      header.push_back("");
    }
    if (needsInput_) {
      header.push_back("var __basic_input_lines = null;");
      header.push_back("var __basic_input_at = 0;");
      header.push_back("function __basic_input(prompt) {");
      if (needsPending_) {
        header.push_back(
            "  if (prompt) { process.stdout.write(prompt); "
            "__basic_tail = true; }");
      } else {
        header.push_back("  if (prompt) process.stdout.write(prompt);");
      }
      header.push_back("  if (__basic_input_lines === null) {");
      header.push_back(
          "    __basic_input_lines = require(\"fs\").readFileSync(0, "
          "\"utf8\").split(\"\\n\");");
      header.push_back("  }");
      header.push_back(
          "  var line = __basic_input_at < __basic_input_lines.length ? "
          "__basic_input_lines[__basic_input_at++] : \"\";");
      header.push_back("  return line;");
      header.push_back("}");
      header.push_back("");
      noteOnce("input-node",
               "INPUT in translated JavaScript reads stdin with "
               "require(\"fs\") (Node-only).");
    }
    if (needsPending_) {
      header.push_back("var __basic_tail = false;");
      header.push_back("");
    }
    std::vector<std::string> all = header;
    all.insert(all.end(), lines_.begin(), lines_.end());
    std::string text;
    for (size_t i = 0; i < all.size(); ++i) {
      if (i > 0) text += "\n";
      text += all[i];
    }
    text += "\n";
    return {text, counts_};
  }

 private:
  std::string indentStr() const {
    std::string out;
    for (long i = 0; i < indentLevel_; ++i) out += "  ";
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
  void stubStmt(const std::string& detail, const std::string& construct) {
    markUnsupported(report_, construct, detail);
    emitLine("throw new Error(" + jsonString("IrohRedux: " + detail) + ");");
  }

  void progHoist(const std::string& name, const std::string& kind) {
    if (!progDeclSet_.count(name)) {
      progDeclSet_.insert(name);
      progDecls_.push_back(name);
      if (kind == "read") {
        noteOnce("unwritten-read:" + name,
                 "the BASIC program reads variable '" + name +
                     "' before any assignment (BASIC reads an unwritten "
                     "variable as 0, or \"\" for string names), so the name "
                     "hoists to a program-level var initialized that way");
      } else if (kind == "for") {
        noteOnce("for-namespace:" + name,
                 "the BASIC program declares loop variable '" + name +
                     "' inside another loop's body: BASIC has one "
                     "program-wide variable namespace (basic.py's "
                     "interpreter keeps a single program-wide vars dict), "
                     "so the name hoists to a program-level var instead of "
                     "a block-scoped let inside the loop body");
      } else if (kind == "block") {
        noteOnce("block-namespace",
                 "the BASIC program declares a variable inside a loop or "
                 "IF body: BASIC has one program-wide variable namespace "
                 "(basic.py's interpreter keeps a single program-wide vars "
                 "dict), so the declaration hoists to a program-level var "
                 "and the site becomes a bare assignment instead of a "
                 "block-scoped let inside the block");
      } else {
        noteOnce("sub-namespace",
                 "the BASIC program declares a variable inside a GOSUB "
                 "subroutine: BASIC has one program-wide variable "
                 "namespace (basic.py's interpreter keeps a single "
                 "program-wide vars dict), so the declaration hoists to a "
                 "program-level var shared with the mainline instead of a "
                 "function-scoped let");
      }
    }
  }

  bool readsName(const Json& node, const std::string& name) const {
    if (!node.is_array()) return false;
    if (ihTag(node) == "var") {
      const Json& v = ihAt(node, 1);
      if (v.is_string() && v.as_string() == name) return true;
    }
    for (const Json& e : node.as_array()) {
      if (e.is_array() && readsName(e, name)) return true;
    }
    return false;
  }

  bool dispatchDecl() const { return gotoPlan_ && !curInSub_; }

  void hoistDecl(const std::string& name) {
    if (gotoPlan_ && !curInSub_ && !progDeclSet_.count(name)) {
      gotoPlan_->decls.push_back(name);
    }
  }

  static int basicBinPrec(const std::string& op) {
    if (op == "OR") return 1;
    if (op == "AND") return 2;
    if (op == "=" || op == "<>" || op == "<" || op == "<=" || op == ">" ||
        op == ">=") {
      return 3;
    }
    if (op == "+" || op == "-") return 4;
    if (op == "*" || op == "/" || op == "%") return 5;
    return 1;  // BIN_PREC[op] || 1
  }

  int exprPrec(const Json& node) const {
    if (!node.is_array()) return 7;
    std::string tag = ihTag(node);
    if (tag == "bin") return basicBinPrec(ihAt(node, 1).is_string()
                                              ? ihAt(node, 1).as_string()
                                              : std::string());
    if (tag == "un") return 6;
    return 7;
  }

  static std::string basicStr(const Json& v) {
    return v.is_string() ? v.as_string() : std::string();
  }

  std::string expr(const Json& node, int parentPrec, bool valueCtx) {
    if (!node.is_array()) return "undefined";
    int prec = exprPrec(node);
    std::string tag = ihTag(node);
    std::string out;
    if (tag == "num") {
      const Json& v = ihAt(node, 1);
      out = v.is_number() ? jsNumberToString(v.as_number())
                          : stringifyJson(v);
    } else if (tag == "str") {
      out = jsonString(basicStr(ihAt(node, 1)));
    } else if (tag == "var") {
      std::string name = basicStr(ihAt(node, 1));
      if (!declared_.count(name) && !dimmed_.count(name)) {
        declared_.insert(name);
        progHoist(name, "read");
      }
      out = name;
    } else if (tag == "arr") {
      std::string name = basicStr(ihAt(node, 1));
      if (!dimmed_.count(name)) {
        markUnsupported(report_, "ArrayExpression",
                        "array '" + name + "' is used without DIM");
        out = "(function() { throw new Error(" +
              jsonString("IrohRedux: array '" + name +
                         "' is used without DIM") +
              "); })()";
      } else {
        out = name;
        const Json& idx = ihAt(node, 2);
        if (idx.is_array()) {
          for (const Json& e : idx.as_array()) {
            out += "[" + expr(e, 0, true) + "]";
          }
        }
      }
    } else if (tag == "bin") {
      std::string op = basicStr(ihAt(node, 1));
      if (op == "%") {
        needsPymod_ = true;
        out = "__iroh_pymod(" + expr(ihAt(node, 2), 7, true) + ", " +
              expr(ihAt(node, 3), 7, true) + ")";
      } else if (op == "AND" || op == "OR") {
        std::string jsOp = op == "AND" ? "&&" : "||";
        std::string raw = expr(ihAt(node, 2), prec, false) + " " + jsOp +
                          " " + expr(ihAt(node, 3), prec + 1, false);
        if (valueCtx) {
          noteOnce("basic-bool-1-0",
                   "the BASIC program stores or prints a boolean value (a "
                   "comparison, AND, OR or NOT result): BASIC boolean "
                   "values print as 1/0 (basic.py's format_value prints "
                   "True as \"1\"), so the emitted expression is a ternary "
                   "to 1/0 instead of a raw JavaScript true/false");
          out = "((" + raw + ") ? 1 : 0)";
        } else {
          out = raw;
        }
      } else {
        std::string jsOp = op;
        if (op == "=") jsOp = "===";
        else if (op == "<>") jsOp = "!==";
        std::string raw = expr(ihAt(node, 2), prec, true) + " " + jsOp +
                          " " + expr(ihAt(node, 3), prec + 1, true);
        bool isCmp = op == "=" || op == "<>" || op == "<" || op == "<=" ||
                     op == ">" || op == ">=";
        if (valueCtx && isCmp) {
          noteOnce("basic-bool-1-0",
                   "the BASIC program stores or prints a boolean value (a "
                   "comparison, AND, OR or NOT result): BASIC boolean "
                   "values print as 1/0 (basic.py's format_value prints "
                   "True as \"1\"), so the emitted expression is a ternary "
                   "to 1/0 instead of a raw JavaScript true/false");
          out = "((" + raw + ") ? 1 : 0)";
        } else {
          out = raw;
        }
      }
    } else if (tag == "un") {
      std::string op = basicStr(ihAt(node, 1));
      if (op == "NOT") {
        std::string raw = "!" + expr(ihAt(node, 2), 6, false);
        if (valueCtx) {
          noteOnce("basic-bool-1-0",
                   "the BASIC program stores or prints a boolean value (a "
                   "comparison, AND, OR or NOT result): BASIC boolean "
                   "values print as 1/0 (basic.py's format_value prints "
                   "True as \"1\"), so the emitted expression is a ternary "
                   "to 1/0 instead of a raw JavaScript true/false");
          out = "((" + raw + ") ? 1 : 0)";
        } else {
          out = raw;
        }
      } else {
        out = "-" + expr(ihAt(node, 2), 6, true);
      }
    } else {
      markUnsupported(report_, "expression",
                      "expression '" + tag + "' is not in the v1 scope");
      out = "(function() { throw new Error(" +
            jsonString("IrohRedux: expression '" + tag +
                       "' is not in the v1 scope") +
            "); })()";
    }
    if (prec < parentPrec) return "(" + out + ")";
    return out;
  }

  void emitPrint(const Json& items) {
    counts_.outputs += 1;
    if (!items.is_array() || items.as_array().empty()) {
      logSites_.push_back(lines_.size());
      emitLine("console.log();");
      return;
    }
    std::vector<std::string> parts;
    bool trailing = false;
    for (const Json& item : items.as_array()) {
      const Json& sep = ihAt(item, 1);
      std::string sepStr = sep.is_string() ? sep.as_string() : "";
      bool hasSep = sep.is_string();
      std::string piece = expr(ihAt(item, 0), 0, true);
      if (!parts.empty() && exprPrec(ihAt(item, 0)) == 4) {
        noteOnce("print-glue-prec",
                 "the PRINT statement glues its values into one line, and "
                 "a following + or - item would fold into the JavaScript "
                 "string concatenation instead of adding up first; the "
                 "item emits parenthesized so JavaScript folds it as one "
                 "value");
        piece = "(" + piece + ")";
      }
      parts.push_back(piece);
      if (hasSep && sepStr == ";") {
        parts.push_back("\"\"");
        trailing = true;
      } else if (hasSep && sepStr == ",") {
        noteOnce("print-zone",
                 "PRINT with ',' separates values with one space "
                 "(basic.py appends a single space after a comma-separated "
                 "value); translated as a space.");
        parts.push_back("\" \"");
        trailing = true;
      } else {
        trailing = false;
      }
    }
    std::string joined;
    for (size_t i = 0; i < parts.size(); ++i) {
      if (i > 0) joined += " + ";
      joined += parts[i];
    }
    if (trailing) {
      needsPending_ = true;
      noteOnce("print-trailing",
               "PRINT with a trailing separator holds its text on an open "
               "line instead of printing a newline (basic.py keeps a "
               "pending output buffer that the next PRINT closes or the "
               "end of the run flushes); translated as a "
               "process.stdout.write plus a line-open flag closed at the "
               "next PRINT or at END (Node-only).");
      emitLine("process.stdout.write(" + joined + "); __basic_tail = true;");
    } else {
      logSites_.push_back(lines_.size());
      emitLine("console.log(" + joined + ");");
    }
  }
  // Declaration prefix for a first declaration site, computed
  // before the value expression runs (the JS string concatenation
  // evaluates in the same order).
  std::string declPrefix(const std::string& name) {
    return (dispatchDecl() || progDeclSet_.count(name)) ? "" : "let ";
  }

  long emitSeq(const std::vector<BasicSlot>& items, long from, long to,
               const std::map<long long, BasicRange>& subRanges, bool inSub,
               bool isFlat) {
    curInSub_ = inSub;
    long ii = from;
    while (ii < to) {
      if (isFlat) {
        bool skipped = false;
        for (long long t : subTargets_) {
          auto it = subRanges.find(t);
          if (it != subRanges.end() && ii >= it->second.start &&
              ii < it->second.end) {
            ii = it->second.end;
            skipped = true;
            break;
          }
        }
        if (skipped) continue;
      }
      const Json& s = items[static_cast<size_t>(ii)].stmt;
      std::string kind = ihTag(s);
      if (kind == "rem") {
        ii += 1;
        continue;
      }
      if (kind == "let") {
        counts_.variables += 1;
        std::string name = basicStr(ihAt(s, 1));
        hoistDecl(name);
        if (!declared_.count(name)) {
          declared_.insert(name);
          if (curInSub_) {
            progHoist(name, "sub");
          } else if (indentLevel_ > 0 && !dispatchDecl()) {
            progHoist(name, "block");
          } else if (readsName(ihAt(s, 2), name)) {
            progHoist(name, "read");
          }
          std::string prefix = declPrefix(name);
          emitLine(prefix + name + " = " + expr(ihAt(s, 2), 0, true) + ";");
        } else {
          emitLine(name + " = " + expr(ihAt(s, 2), 0, true) + ";");
        }
        ii += 1;
        continue;
      }
      if (kind == "setelem") {
        std::string name = basicStr(ihAt(s, 1));
        if (!dimmed_.count(name)) {
          stubStmt("array '" + name + "' is assigned without DIM",
                   "ArrayExpression");
          ii += 1;
          continue;
        }
        std::string target = name;
        const Json& idx = ihAt(s, 2);
        if (idx.is_array()) {
          for (const Json& e : idx.as_array()) {
            target += "[" + expr(e, 0, true) + "]";
          }
        }
        emitLine(target + " = " + expr(ihAt(s, 3), 0, true) + ";");
        ii += 1;
        continue;
      }
      if (kind == "dim") {
        std::string name = basicStr(ihAt(s, 1));
        dimmed_.insert(name);
        needsDim_ = true;
        std::string fill =
            (!name.empty() && name[name.size() - 1] == '$') ? "\"\"" : "0";
        std::string sizes;
        const Json& dims = ihAt(s, 2);
        if (dims.is_array()) {
          bool first = true;
          for (const Json& e : dims.as_array()) {
            if (!first) sizes += ", ";
            first = false;
            sizes += expr(e, 0, true);
          }
        }
        hoistDecl(name);
        if (!declared_.count(name)) {
          declared_.insert(name);
          if (curInSub_) {
            progHoist(name, "sub");
          } else if (indentLevel_ > 0 && !dispatchDecl()) {
            progHoist(name, "block");
          }
          std::string prefix = declPrefix(name);
          emitLine(prefix + name + " = __basic_dim([" + sizes + "], " +
                   fill + ");");
        } else {
          emitLine(name + " = __basic_dim([" + sizes + "], " + fill + ");");
        }
        ii += 1;
        continue;
      }
      if (kind == "print") {
        emitPrint(ihAt(s, 1));
        ii += 1;
        continue;
      }
      if (kind == "input") {
        needsInput_ = true;
        const Json& prompt = ihAt(s, 1);
        const Json& names = ihAt(s, 2);
        if (names.is_array()) {
          size_t jj = 0;
          for (const Json& nv : names.as_array()) {
            std::string name = basicStr(nv);
            bool hasPrompt = jj == 0 && !prompt.is_null();
            if (hasPrompt) needsPending_ = true;
            std::string call = "__basic_input(" +
                               (jj == 0 && !prompt.is_null()
                                    ? jsonString(basicStr(prompt))
                                    : std::string("null")) +
                               ")";
            hoistDecl(name);
            bool isStr = !name.empty() && name[name.size() - 1] == '$';
            std::string rhs = isStr ? call : "Number(" + call + ")";
            if (!declared_.count(name)) {
              declared_.insert(name);
              if (curInSub_) {
                progHoist(name, "sub");
              } else if (indentLevel_ > 0 && !dispatchDecl()) {
                progHoist(name, "block");
              }
              std::string prefix = declPrefix(name);
              emitLine(prefix + name + " = " + rhs + ";");
            } else {
              emitLine(name + " = " + rhs + ";");
            }
            jj += 1;
          }
        }
        noteOnce("input-lines",
                 "INPUT reads one line per variable; a comma-separated "
                 "line is not split (BASIC reads several values from one "
                 "line).");
        ii += 1;
        continue;
      }
      if (kind == "if") {
        counts_.conditionals += 1;
        emitLine("if (" + expr(ihAt(s, 1), 0, false) + ") {");
        indentLevel_ += 1;
        emitStmtList(ihAt(s, 2), subRanges, inSub);
        indentLevel_ -= 1;
        const Json& els = ihAt(s, 3);
        if (els.is_array() && !els.as_array().empty()) {
          emitLine("} else {");
          indentLevel_ += 1;
          emitStmtList(els, subRanges, inSub);
          indentLevel_ -= 1;
        }
        emitLine("}");
        ii += 1;
        continue;
      }
      if (kind == "for") {
        counts_.loops += 1;
        long depth = 1;
        long nextIdx = -1;
        for (long jj = ii + 1; jj < to; ++jj) {
          std::string k = ihTag(items[static_cast<size_t>(jj)].stmt);
          if (k == "for") depth += 1;
          if (k == "next") {
            depth -= 1;
            if (depth == 0) {
              nextIdx = jj;
              break;
            }
          }
        }
        std::string varName = basicStr(ihAt(s, 1));
        if (nextIdx == -1) {
          stubStmt("FOR '" + varName + "' has no matching NEXT in the v1 scope",
                   "ForStatement");
          ii += 1;
          continue;
        }
        hoistDecl(varName);
        if (!declared_.count(varName)) {
          declared_.insert(varName);
          if (curInSub_) {
            progHoist(varName, "sub");
          } else if (indentLevel_ > 0 && !dispatchDecl()) {
            progHoist(varName, "for");
          } else if (readsName(ihAt(s, 2), varName) ||
                     readsName(ihAt(s, 3), varName) ||
                     readsName(ihAt(s, 4), varName)) {
            progHoist(varName, "read");
          }
          std::string prefix = declPrefix(varName);
          emitLine(prefix + varName + ";");
        }
        const Json& stepNode = ihAt(s, 4);
        bool stepNull = stepNode.is_null();
        std::string stepExpr = stepNull ? "1" : expr(stepNode, 0, true);
        // JS: an absent step defaults stepVal to 1, so a step-less
        // FOR takes the literal-step path.
        bool stepIsLiteral = stepNull;
        double stepVal = 1;
        if (!stepNull && ihTag(stepNode) == "num" &&
            ihAt(stepNode, 1).is_number()) {
          stepIsLiteral = true;
          stepVal = ihAt(stepNode, 1).as_number();
        }
        std::string stepName;
        std::string test;
        if (stepIsLiteral && stepVal >= 0) {
          test = varName + " <= " + expr(ihAt(s, 3), 0, true);
        } else if (stepIsLiteral) {
          test = varName + " >= " + expr(ihAt(s, 3), 0, true);
        } else {
          stepCounter_ += 1;
          stepName = "__basic_step_" + std::to_string(stepCounter_);
          test = "(" + stepName + " >= 0 ? " + varName + " <= " +
                 expr(ihAt(s, 3), 0, true) + " : " + varName + " >= " +
                 expr(ihAt(s, 3), 0, true) + ")";
        }
        if (!stepIsLiteral) {
          hoistDecl(stepName);
          if (!declared_.count(stepName)) {
            declared_.insert(stepName);
            if (curInSub_) progHoist(stepName, "sub");
            std::string prefix = declPrefix(stepName);
            emitLine(prefix + stepName + " = " + stepExpr + ";");
          }
        }
        emitLine("for (" + varName + " = " + expr(ihAt(s, 2), 0, true) +
                 "; " + test + "; " + varName + " += " +
                 (stepIsLiteral ? stepExpr : stepName) + ") {");
        indentLevel_ += 1;
        emitSeq(items, ii + 1, nextIdx, subRanges, inSub, isFlat);
        indentLevel_ -= 1;
        emitLine("}");
        ii = nextIdx + 1;
        continue;
      }
      if (kind == "next") {
        stubStmt("NEXT without a matching FOR", "ForStatement");
        ii += 1;
        continue;
      }
      if (kind == "while") {
        counts_.loops += 1;
        long depth = 1;
        long wendIdx = -1;
        for (long jj = ii + 1; jj < to; ++jj) {
          std::string k = ihTag(items[static_cast<size_t>(jj)].stmt);
          if (k == "while") depth += 1;
          if (k == "wend") {
            depth -= 1;
            if (depth == 0) {
              wendIdx = jj;
              break;
            }
          }
        }
        if (wendIdx == -1) {
          stubStmt("WHILE has no matching WEND in the v1 scope",
                   "WhileStatement");
          ii += 1;
          continue;
        }
        emitLine("while (" + expr(ihAt(s, 1), 0, false) + ") {");
        indentLevel_ += 1;
        emitSeq(items, ii + 1, wendIdx, subRanges, inSub, isFlat);
        indentLevel_ -= 1;
        emitLine("}");
        ii = wendIdx + 1;
        continue;
      }
      if (kind == "wend") {
        stubStmt("WEND without a matching WHILE", "WhileStatement");
        ii += 1;
        continue;
      }
      if (kind == "gosub") {
        long long target = ihLineNum(ihAt(s, 1));
        if (!subRanges.count(target)) {
          stubStmt("GOSUB target line " + std::to_string(target) +
                       " does not exist",
                   "GOSUB");
        } else {
          emitLine("__gosub_" + std::to_string(target) + "();");
        }
        ii += 1;
        continue;
      }
      if (kind == "goto") {
        long long target = ihLineNum(ihAt(s, 1));
        if (gotoPlan_ && !inSub) {
          auto ti = gotoPlan_->byTarget.find(target);
          if (ti != gotoPlan_->byTarget.end() && ti->second.ok) {
            emitLine("__pc = " + std::to_string(ti->second.slot) +
                     "; continue __pcw;");
            return to;  // dead code after an unconditional jump
          }
          stubStmt(ti != gotoPlan_->byTarget.end()
                       ? ti->second.reason
                       : "GOTO line " + std::to_string(target) +
                             " is not in the v1 scope",
                   "GOTO");
        } else if (gotoPlan_ && inSub) {
          stubStmt(
              "a GOTO inside a GOSUB subroutine is not in the v1 scope "
              "(it cannot leave the subroutine)",
              "GOTO");
        } else {
          stubStmt("GOTO line " + std::to_string(target) +
                       " is not in the v1 scope (the pc-dispatch transform "
                       "is the follow-up)",
                   "GOTO");
        }
        ii += 1;
        continue;
      }
      if (kind == "return") {
        if (inSub) {
          emitLine("return;");
        } else {
          stubStmt("RETURN outside a GOSUB subroutine", "RETURN");
        }
        ii += 1;
        continue;
      }
      if (kind == "end" || kind == "stop") {
        exitSites_.push_back(lines_.size());
        emitLine("process.exit(0);");
        ii += 1;
        continue;
      }
      stubStmt("statement '" + kind + "' is not in the v1 scope", kind);
      ii += 1;
    }
    return ii;
  }

  void emitStmtList(const Json& stmts,
                    const std::map<long long, BasicRange>& subRanges,
                    bool inSub) {
    std::vector<BasicSlot> items;
    if (stmts.is_array()) {
      for (const Json& st : stmts.as_array()) {
        items.push_back({st, 0, false});
      }
    }
    emitSeq(items, 0, static_cast<long>(items.size()), subRanges, inSub,
            false);
  }

  void collectIfGotos(const Json& stmts, std::vector<long long>& acc) const {
    if (!stmts.is_array()) return;
    for (const Json& st : stmts.as_array()) {
      if (!st.is_array()) continue;
      std::string tag = ihTag(st);
      if (tag == "goto") acc.push_back(ihLineNum(ihAt(st, 1)));
      if (tag == "if") {
        collectIfGotos(ihAt(st, 2), acc);
        collectIfGotos(ihAt(st, 3), acc);
      }
    }
  }

  bool makeGotoPlan(const std::vector<BasicSlot>& flat,
                    const std::map<long long, long>& lineMap,
                    const std::map<long long, BasicRange>& subRanges) {
    std::vector<long long> targets;
    for (const BasicSlot& s : flat) {
      std::string tag = ihTag(s.stmt);
      if (tag == "goto") targets.push_back(ihLineNum(ihAt(s.stmt, 1)));
      if (tag == "if") {
        collectIfGotos(ihAt(s.stmt, 2), targets);
        collectIfGotos(ihAt(s.stmt, 3), targets);
      }
    }
    if (targets.empty()) return false;
    std::vector<BasicRange> subs;
    for (const auto& kv : subRanges) subs.push_back(kv.second);
    std::vector<std::pair<long, long>> pairs;
    std::vector<long> fstack;
    std::vector<long> wstack;
    for (long ii = 0; ii < static_cast<long>(flat.size()); ++ii) {
      std::string k = ihTag(flat[static_cast<size_t>(ii)].stmt);
      if (k == "for") {
        fstack.push_back(ii);
      } else if (k == "next" && !fstack.empty()) {
        pairs.push_back({fstack.back(), ii});
        fstack.pop_back();
      } else if (k == "while") {
        wstack.push_back(ii);
      } else if (k == "wend" && !wstack.empty()) {
        pairs.push_back({wstack.back(), ii});
        wstack.pop_back();
      }
    }
    GotoPlan plan;
    std::set<long long> caseSet;
    for (long long t : targets) {
      if (plan.byTarget.count(t)) continue;
      auto it = lineMap.find(t);
      if (it == lineMap.end()) {
        plan.byTarget[t] = {-1, false,
                            "GOTO line " + std::to_string(t) +
                                " does not exist"};
        continue;
      }
      long long slot = it->second;
      bool inSub = false;
      for (const BasicRange& r : subs) {
        if (slot >= r.start && slot < r.end) {
          inSub = true;
          break;
        }
      }
      if (inSub) {
        plan.byTarget[t] = {
            slot, false,
            "a GOTO cannot target line " + std::to_string(t) +
                " because the GOSUB subroutine lives there (subroutines "
                "lower to functions, so the line cannot be jumped into "
                "in the v1 scope)"};
        continue;
      }
      bool inBody = false;
      for (const auto& p : pairs) {
        if (slot > p.first && slot <= p.second) {
          inBody = true;
          break;
        }
      }
      if (inBody) {
        plan.byTarget[t] = {
            slot, false,
            "a GOTO cannot target line " + std::to_string(t) +
                " inside a loop body in the v1 scope (the body lowers "
                "to structured JavaScript; entering it without the loop "
                "header is not representable)"};
        continue;
      }
      plan.byTarget[t] = {slot, true, ""};
      caseSet.insert(slot);
    }
    long mainStart = 0;
    for (; mainStart < static_cast<long>(flat.size()); ++mainStart) {
      bool inside = false;
      for (const BasicRange& r : subs) {
        if (mainStart >= r.start && mainStart < r.end) {
          inside = true;
          break;
        }
      }
      if (!inside) break;
    }
    plan.caseStarts.assign(caseSet.begin(), caseSet.end());
    for (long i = static_cast<long>(plan.caseStarts.size()) - 1; i >= 0;
         --i) {
      if (plan.caseStarts[static_cast<size_t>(i)] == mainStart) {
        plan.caseStarts.erase(plan.caseStarts.begin() + i);
      }
    }
    plan.caseStarts.insert(plan.caseStarts.begin(), mainStart);
    gotoPlanBox_.push_back(plan);
    gotoPlan_ = &gotoPlanBox_.back();
    return true;
  }

  void emitDispatch(const std::vector<BasicSlot>& flat,
                    const std::map<long long, BasicRange>& subRanges) {
    if (!gotoPlan_->hasDeclSpliceAt) {
      gotoPlan_->declSpliceAt = lines_.size();
      gotoPlan_->hasDeclSpliceAt = true;
    }
    emitLine("// pc-dispatch machine (Amendment A7): __pc walks the flat "
             "line slots, the way");
    emitLine("// basic.py's interpreter does; a GOTO is a jump of __pc, "
             "nothing more.");
    emitLine("var __pc = " + std::to_string(gotoPlan_->caseStarts[0]) + ";");
    emitLine("__pcw: while (true) {");
    indentLevel_ += 1;
    emitLine("switch (__pc) {");
    indentLevel_ += 1;
    for (size_t ii = 0; ii < gotoPlan_->caseStarts.size(); ++ii) {
      long start = static_cast<long>(gotoPlan_->caseStarts[ii]);
      long next = ii + 1 < gotoPlan_->caseStarts.size()
                      ? static_cast<long>(gotoPlan_->caseStarts[ii + 1])
                      : static_cast<long>(flat.size());
      const BasicSlot& slotRef = flat[static_cast<size_t>(start)];
      std::string cmt =
          slotRef.hasLine ? "  // line " + std::to_string(slotRef.line) : "";
      emitLine("case " + std::to_string(start) + ":" + cmt);
      emitSeq(flat, start, next, subRanges, false, true);
      if (ii + 1 < gotoPlan_->caseStarts.size()) {
        emitLine("__pc = " + std::to_string(next) + "; continue __pcw;");
      } else {
        emitLine("break __pcw;");
      }
    }
    emitLine("default: break __pcw;");
    indentLevel_ -= 1;
    emitLine("}");
    indentLevel_ -= 1;
    emitLine("}");
    std::set<std::string> seen;
    std::vector<std::string> decls;
    for (const std::string& n : gotoPlan_->decls) {
      if (!seen.count(n)) {
        seen.insert(n);
        decls.push_back("var " + n + ";");
      }
    }
    if (!decls.empty()) {
      size_t at = gotoPlan_->declSpliceAt;
      lines_.insert(lines_.begin() + static_cast<long>(at), decls.begin(),
                    decls.end());
      for (size_t& idx : logSites_) {
        if (idx >= at) idx += decls.size();
      }
      for (size_t& idx : exitSites_) {
        if (idx >= at) idx += decls.size();
      }
    }
  }

  Report& report_;
  std::vector<std::string> lines_;
  long indentLevel_ = 0;
  bool needsPymod_ = false;
  bool needsInput_ = false;
  bool needsDim_ = false;
  bool needsPending_ = false;
  std::vector<size_t> logSites_;
  std::vector<size_t> exitSites_;
  LegCounts counts_;
  std::set<std::string> declared_;
  std::set<std::string> dimmed_;
  std::set<std::string> noted_;
  std::vector<long long> subTargets_;
  long stepCounter_ = 0;
  std::vector<GotoPlan> gotoPlanBox_;
  GotoPlan* gotoPlan_ = nullptr;
  bool curInSub_ = false;
  std::vector<std::string> progDecls_;
  std::set<std::string> progDeclSet_;
};

}  // namespace detail

// ------------------------------------------------------------------
// Drivers — translateFromIrohscript / translateFromBasic.
// ------------------------------------------------------------------

inline Result translate_irohscript_to_js(
    const std::string& code, const BridgeOptions& options = BridgeOptions()) {
  Report report;
  report.from = "irohscript";
  report.to = "javascript";
  report.staticOnly = true;
  Json ast = detail::runIrohscriptPython(code, options,
                                         detail::irohscriptAstHelper(),
                                         "IrohScript");
  detail::IrohAstJSEmitter emitter(report);
  detail::IrohAstJSEmitter::Out out = emitter.run(ast);
  detail::finishSourceLeg(report, out.counts);
  return {out.text, report};
}

inline Result translate_basic_to_js(
    const std::string& code, const BridgeOptions& options = BridgeOptions()) {
  Report report;
  report.from = "basic";
  report.to = "javascript";
  report.staticOnly = true;
  Json prog = detail::runIrohscriptPython(code, options,
                                          detail::basicAstHelper(), "BASIC");
  detail::BasicJSEmitter emitter(report);
  detail::BasicJSEmitter::Out out = emitter.run(prog);
  detail::finishSourceLeg(report, out.counts);
  return {out.text, report};
}

}  // namespace translate
}  // namespace iroh
