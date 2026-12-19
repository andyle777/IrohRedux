// IrohRedux translator — C++ port, slice 2: the Python ->
// JavaScript leg of src/translate.js (static-only).
//
// The JS implementation is the reference. This header ports
// runPythonAst + makePyJSEmitter + translateFromPython
// (src/translate.js lines ~2151-2734) behaviour-for-behaviour:
//
//   * The Python AST comes from python3 itself: the same embedded
//     stdlib helper the JS side uses is run as a subprocess, the
//     source goes in on stdin, the AST comes back as JSON and is
//     parsed with iroh.hpp's Json. No hand-rolled Python parser,
//     exactly as in JS.
//   * A Python syntax error throws std::runtime_error out of
//     translate_py_to_js with the JS message shape
//     ("Iroh.translate: Python parse failed: <last stderr line>"),
//     mirroring how the error escapes Iroh.translate in JS.
//   * The emitter is a literal port of the JS emitter, including
//     the open-slice behaviour as corrected on the JS side in
//     run 5: slice arguments are emitted per present bound
//     (xs[:2] -> xs.slice(0, 2), xs[1:] -> xs.slice(1),
//     xs[:] -> xs.slice()). The pre-fix JS emitted `xs.slice(, 2)`
//     for xs[:2] — unparseable text under an ok:true report; the
//     probe in test_translate_py.cpp now asserts the corrected
//     text and runs it.

#pragma once

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <set>
#include <stdexcept>
#include <string>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "iroh.hpp"
#include "iroh_translate.hpp"

namespace iroh {
namespace translate {
namespace detail {

// The JS PYTHON_AST_HELPER, verbatim (the array in translate.js
// joined with "\n"): reads source on stdin, writes the AST as JSON
// on stdout.
inline const char* pythonAstHelper() {
  return "import ast, json, sys\n"
         "def conv(n):\n"
         "    if isinstance(n, ast.AST):\n"
         "        d = {'_type': type(n).__name__}\n"
         "        for f, v in ast.iter_fields(n):\n"
         "            d[f] = conv(v)\n"
         "        return d\n"
         "    if isinstance(n, list):\n"
         "        return [conv(x) for x in n]\n"
         "    if n is None or isinstance(n, (str, int, float, bool)):\n"
         "        return n\n"
         "    return {'_type': '_Value', 'value': str(n)}\n"
         "src = sys.stdin.read()\n"
         "tree = ast.parse(src)\n"
         "sys.stdout.write(json.dumps(conv(tree)))";
}

inline std::string readAllFd(int fd) {
  std::string out;
  char buf[8192];
  ssize_t n;
  while ((n = ::read(fd, buf, sizeof(buf))) > 0) {
    out.append(buf, static_cast<size_t>(n));
  }
  return out;
}

// JS runPythonAst: spawn python3 with the helper, feed the source
// on stdin, parse stdout as JSON. Throws std::runtime_error with
// the JS messages on spawn failure / parse failure.
inline Json runPythonAst(const std::string& code) {
  // A child that dies before reading must not take this process
  // down with SIGPIPE while the source is being written.
  static const bool kSigpipeIgnored = [] {
    std::signal(SIGPIPE, SIG_IGN);
    return true;
  }();
  (void)kSigpipeIgnored;

  int inPipe[2], outPipe[2], errPipe[2], execPipe[2];
  if (::pipe(inPipe) != 0 || ::pipe(outPipe) != 0 || ::pipe(errPipe) != 0 ||
      ::pipe(execPipe) != 0) {
    throw std::runtime_error("Iroh.translate: could not create pipes for python3");
  }
  ::fcntl(execPipe[1], F_SETFD, FD_CLOEXEC);

  pid_t pid = ::fork();
  if (pid < 0) {
    throw std::runtime_error("Iroh.translate: could not fork for python3");
  }
  if (pid == 0) {
    // Child: stdin/stdout/stderr onto the pipes, then exec. The
    // exec pipe's write end is CLOEXEC: a successful exec closes
    // it (parent reads EOF); on failure the errno goes through it.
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
    ::execlp("python3", "python3", "-c", pythonAstHelper(),
             static_cast<char*>(nullptr));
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
    if (childErr == ENOENT) {
      throw std::runtime_error(
          "Iroh.translate: python3 was not found on PATH (needed to parse "
          "Python source)");
    }
    throw std::runtime_error("Iroh.translate: Python parse failed: " +
                             std::string(std::strerror(childErr)));
  }
  // The helper reads stdin to EOF before writing anything, so
  // writing in full and then reading cannot deadlock.
  size_t off = 0;
  while (off < code.size()) {
    ssize_t w = ::write(inPipe[1], code.data() + off, code.size() - off);
    if (w <= 0) break;
    off += static_cast<size_t>(w);
  }
  ::close(inPipe[1]);
  std::string outText = readAllFd(outPipe[0]);
  ::close(outPipe[0]);
  std::string errText = readAllFd(errPipe[0]);
  ::close(errPipe[0]);
  int status = 0;
  ::waitpid(pid, &status, 0);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    // JS: the last non-empty line of stderr.
    std::string last;
    size_t pos = 0;
    while (pos <= errText.size()) {
      size_t nl = errText.find('\n', pos);
      std::string line = errText.substr(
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
    if (last.empty()) {
      last = "python3 exited with status " +
             std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    }
    throw std::runtime_error("Iroh.translate: Python parse failed: " + last);
  }
  return iroh::detail::JsonParser(outText).parse();
}

// ------------------------------------------------------------------
// Python AST (JSON) access helpers. A field that is absent or null
// reads as a null Json, mirroring the JS emitter's truthiness
// checks (nodes are objects; everything else is falsy here).
// ------------------------------------------------------------------

inline std::string pyType(const Json& n) {
  if (!n.is_object()) return "";
  const Json& t = n["_type"];
  return t.is_string() ? t.as_string() : "";
}
inline bool pyIsNode(const Json& n) { return n.is_object(); }
inline const Json::Array& pyArr(const Json& n, const char* key) {
  static const Json::Array kEmpty;
  const Json& v = n[key];
  return v.is_array() ? v.as_array() : kEmpty;
}
inline std::string pyStr(const Json& n, const char* key) {
  const Json& v = n[key];
  return v.is_string() ? v.as_string() : "";
}
inline std::string pyOpName(const Json& op) {
  std::string t = pyType(op);
  return t.empty() ? "?" : t;
}

// JS JoinedStr literal-part escaping: backslash, backtick, dollar,
// in that order.
inline std::string pyEscapeTemplate(const std::string& s) {
  std::string out;
  for (char c : s) {
    if (c == '\\') out += "\\\\";
    else if (c == '`') out += "\\`";
    else if (c == '$') out += "\\$";
    else out += c;
  }
  return out;
}

// ------------------------------------------------------------------
// The emitter (JS makePyJSEmitter), a literal port.
// ------------------------------------------------------------------

class PyJSEmitter {
 public:
  explicit PyJSEmitter(Report& report) : report_(report) {}

  std::string run(const Json& ast) {
    scopeStack_.push_back(Scope());
    const Json::Array& body = pyArr(ast, "body");
    for (const Json& s : body) stmt(s);
    scopeStack_.pop_back();
    std::string out;
    for (size_t i = 0; i < lines_.size(); ++i) {
      if (i) out += "\n";
      out += lines_[i];
    }
    return out + "\n";
  }

 private:
  struct Scope {
    std::set<std::string> declared;
    std::set<std::string> globals;
  };

  Report& report_;
  std::vector<std::string> lines_;
  int indentLevel_ = 0;
  std::vector<Scope> scopeStack_;
  std::set<std::string> noted_;

  void noteOnce(const std::string& key, const std::string& text) {
    if (!noted_.count(key)) {
      noted_.insert(key);
      report_.notes.push_back(text);
    }
  }
  std::string indentStr() const {
    std::string s;
    for (int i = 0; i < indentLevel_; ++i) s += "  ";
    return s;
  }
  void emitLine(const std::string& text) { lines_.push_back(indentStr() + text); }
  Scope& currentScope() { return scopeStack_.back(); }
  std::string declareName(const std::string& name) {
    Scope& scope = currentScope();
    if (scope.globals.count(name) || scope.declared.count(name)) return "";
    scope.declared.insert(name);
    return "let ";
  }
  std::string stubExpr(const std::string& detailMsg) {
    markUnsupported(report_, "Unsupported", detailMsg);
    return "(function() { throw new Error(" +
           jsonString("IrohRedux: " + detailMsg) + "); })()";
  }
  void throwLine(const std::string& label) {
    emitLine("throw new Error(" + jsonString("IrohRedux: " + label) + ");");
  }
  static std::string join(const std::vector<std::string>& parts,
                          const std::string& sep) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
      if (i) out += sep;
      out += parts[i];
    }
    return out;
  }
  // JS args[i] past the end is `undefined`, which stringifies into
  // the emitted code; mirror that for the one-argument builtins.
  static std::string argAt(const std::vector<std::string>& args, size_t i) {
    return i < args.size() ? args[i] : "undefined";
  }

  std::string expr(const Json& node) {
    if (!pyIsNode(node) || pyType(node).empty()) {
      return stubExpr("missing expression in Python source");
    }
    const std::string t = pyType(node);
    if (t == "Constant") {
      const Json& v = node["value"];
      if (v.is_null()) return "null";
      if (v.is_string()) return jsonString(v.as_string());
      if (v.is_number()) return jsNumberToString(v.as_number());
      if (v.is_bool()) return v.as_bool() ? "true" : "false";
      return stubExpr("constant of unsupported type");
    }
    if (t == "Name") return pyStr(node, "id");
    if (t == "List" || t == "Tuple") {
      std::vector<std::string> parts;
      for (const Json& e : pyArr(node, "elts")) parts.push_back(expr(e));
      return "[" + join(parts, ", ") + "]";
    }
    if (t == "BinOp") {
      const std::string op = pyOpName(node["op"]);
      std::string l = expr(node["left"]);
      std::string r = expr(node["right"]);
      if (op == "Add") return "(" + l + " + " + r + ")";
      if (op == "Sub") return "(" + l + " - " + r + ")";
      if (op == "Mult") return "(" + l + " * " + r + ")";
      if (op == "Div") return "(" + l + " / " + r + ")";
      if (op == "Mod") {
        // Python % is floored; JS % is truncated. The floored form
        // matches Python for every sign combination.
        return "((" + l + " % " + r + ") + " + r + ") % " + r;
      }
      if (op == "Pow") return "(" + l + " ** " + r + ")";
      if (op == "FloorDiv") return "Math.floor(" + l + " / " + r + ")";
      if (op == "BitAnd") return "(" + l + " & " + r + ")";
      if (op == "BitOr") return "(" + l + " | " + r + ")";
      if (op == "BitXor") return "(" + l + " ^ " + r + ")";
      if (op == "LShift") return "(" + l + " << " + r + ")";
      if (op == "RShift") return "(" + l + " >> " + r + ")";
      return stubExpr("binary operator " + op);
    }
    if (t == "UnaryOp") {
      const std::string op = pyOpName(node["op"]);
      if (op == "USub") return "(-" + expr(node["operand"]) + ")";
      if (op == "UAdd") return "(+" + expr(node["operand"]) + ")";
      if (op == "Not") return "(!" + expr(node["operand"]) + ")";
      if (op == "Invert") return "(~" + expr(node["operand"]) + ")";
      return stubExpr("unary operator " + op);
    }
    if (t == "BoolOp") {
      const std::string op = pyOpName(node["op"]);
      const std::string joiner = op == "And" ? " && " : " || ";
      std::vector<std::string> parts;
      for (const Json& v : pyArr(node, "values")) parts.push_back(expr(v));
      return "(" + join(parts, joiner) + ")";
    }
    if (t == "Compare") {
      std::vector<std::string> parts;
      std::string left = expr(node["left"]);
      const Json::Array& ops = pyArr(node, "ops");
      const Json::Array& comparators = pyArr(node, "comparators");
      for (size_t i = 0; i < ops.size(); ++i) {
        const std::string op = pyOpName(ops[i]);
        static const Json kNull;
        std::string right = expr(i < comparators.size() ? comparators[i] : kNull);
        std::string jsOp;
        if (op == "Eq") jsOp = "==";
        else if (op == "NotEq") jsOp = "!=";
        else if (op == "Lt") jsOp = "<";
        else if (op == "LtE") jsOp = "<=";
        else if (op == "Gt") jsOp = ">";
        else if (op == "GtE") jsOp = ">=";
        if (jsOp.empty()) return stubExpr("comparison operator " + op);
        parts.push_back("(" + left + " " + jsOp + " " + right + ")");
        left = right;
      }
      return join(parts, " && ");
    }
    if (t == "IfExp") {
      return "(" + expr(node["test"]) + " ? " + expr(node["body"]) + " : " +
             expr(node["orelse"]) + ")";
    }
    if (t == "Call") return callExpr(node);
    if (t == "Subscript") {
      const Json& slice = node["slice"];
      if (pyType(slice) == "Slice") {
        std::string lower = pyIsNode(slice["lower"]) ? expr(slice["lower"]) : "";
        std::string upper = pyIsNode(slice["upper"]) ? expr(slice["upper"]) : "";
        if (pyIsNode(slice["step"])) return stubExpr("slice with a step");
        std::string base = expr(node["value"]);
        if (!lower.empty() && !upper.empty()) return base + ".slice(" + lower + ", " + upper + ")";
        if (!upper.empty()) return base + ".slice(0, " + upper + ")";
        if (!lower.empty()) return base + ".slice(" + lower + ")";
        return base + ".slice()";
      }
      return expr(node["value"]) + "[" + expr(slice) + "]";
    }
    if (t == "Attribute") {
      return expr(node["value"]) + "." + pyStr(node, "attr");
    }
    if (t == "JoinedStr") {
      std::vector<std::string> parts;
      parts.push_back("`");
      for (const Json& v : pyArr(node, "values")) {
        if (pyType(v) == "Constant" && v["value"].is_string()) {
          parts.push_back(pyEscapeTemplate(v["value"].as_string()));
        } else if (pyType(v) == "FormattedValue") {
          double conv = v["conversion"].is_number() ? v["conversion"].as_number() : -1;
          if (conv == 115) {
            parts.push_back("${String(" + expr(v["value"]) + ")}");
          } else if (conv == 114) {
            return stubExpr("f-string !r conversion");
          } else if (pyIsNode(v["format_spec"])) {
            return stubExpr("f-string format spec");
          } else {
            parts.push_back("${" + expr(v["value"]) + "}");
          }
        } else {
          return stubExpr("f-string part");
        }
      }
      parts.push_back("`");
      return join(parts, "");
    }
    if (t == "Lambda") {
      std::vector<std::string> params;
      for (const Json& a : pyArr(node["args"], "args")) {
        params.push_back(pyStr(a, "arg"));
      }
      return "(" + join(params, ", ") + ") => " + expr(node["body"]);
    }
    if (t == "Starred") return stubExpr("starred expression");
    if (t == "Await" || t == "Yield" || t == "YieldFrom") {
      return stubExpr(t + " (no async in v1)");
    }
    if (t == "Dict") return stubExpr("dict literal (no objects in the v1 scope)");
    if (t == "NamedExpr") return stubExpr("walrus operator");
    return stubExpr("Python expression " + t);
  }

  std::string callExpr(const Json& node) {
    const Json& func = node["func"];
    std::vector<std::string> args;
    for (const Json& a : pyArr(node, "args")) {
      if (pyType(a) == "Starred") return stubExpr("starred call arguments");
      args.push_back(expr(a));
    }
    if (!pyArr(node, "keywords").empty()) {
      return stubExpr("keyword call arguments");
    }
    if (pyType(func) == "Name") {
      const std::string name = pyStr(func, "id");
      if (name == "print") return "console.log(" + join(args, ", ") + ")";
      if (name == "len") return argAt(args, 0) + ".length";
      if (name == "str") return "String(" + argAt(args, 0) + ")";
      if (name == "int") return "Math.trunc(" + argAt(args, 0) + ")";
      if (name == "float") return "Number(" + argAt(args, 0) + ")";
      if (name == "bool") return "Boolean(" + argAt(args, 0) + ")";
      if (name == "list") return "Array.from(" + argAt(args, 0) + ")";
      if (name == "range") {
        return stubExpr("range() outside a for loop (use it as the for target)");
      }
      return name + "(" + join(args, ", ") + ")";
    }
    if (pyType(func) == "Attribute") {
      std::string obj = expr(func["value"]);
      const std::string attr = pyStr(func, "attr");
      if (attr == "append") return obj + ".push(" + join(args, ", ") + ")";
      if (attr == "upper") return obj + ".toUpperCase()";
      if (attr == "lower") return obj + ".toLowerCase()";
      if (attr == "split") return obj + ".split(" + join(args, ", ") + ")";
      if (attr == "strip") return obj + ".trim()";
      if (attr == "join") return argAt(args, 0) + ".join(" + obj + ")";
      return stubExpr("method ." + attr + " is not in the v1 scope");
    }
    return stubExpr("call of computed callee");
  }

  void assignTarget(const Json& target, const std::string& value) {
    const std::string t = pyType(target);
    if (t == "Name") {
      const std::string id = pyStr(target, "id");
      emitLine(declareName(id) + id + " = " + value + ";");
    } else if (t == "Tuple" || t == "List") {
      std::vector<std::string> plain;
      bool anyNew = false;
      for (const Json& el : pyArr(target, "elts")) {
        if (pyType(el) != "Name") {
          markUnsupported(report_, "Assign",
                          "destructuring assignment to non-name target");
          throwLine("destructuring to non-name target");
          return;
        }
        const std::string id = pyStr(el, "id");
        plain.push_back(id);
        Scope& scope = currentScope();
        if (!scope.globals.count(id) && !scope.declared.count(id)) {
          scope.declared.insert(id);
          anyNew = true;
        }
      }
      emitLine(std::string(anyNew ? "let " : "") + "[" + join(plain, ", ") +
               "] = " + value + ";");
    } else if (t == "Subscript" || t == "Attribute") {
      emitLine(expr(target) + " = " + value + ";");
    } else {
      markUnsupported(report_, "Assign", "assignment target " + t);
      throwLine("assignment target " + t);
    }
  }

  void emitBody(const Json::Array& stmts) {
    if (stmts.empty()) {
      emitLine("// pass");
      return;
    }
    indentLevel_ += 1;
    for (const Json& s : stmts) stmt(s);
    indentLevel_ -= 1;
  }

  static bool isRangeCall(const Json& node) {
    if (pyType(node) != "Call") return false;
    if (pyType(node["func"]) != "Name") return false;
    if (pyStr(node["func"], "id") != "range") return false;
    if (!pyArr(node, "keywords").empty()) return false;
    size_t n = pyArr(node, "args").size();
    return n >= 1 && n <= 3;
  }

  void stmt(const Json& node) {
    if (!pyIsNode(node) || pyType(node).empty()) return;
    const std::string t = pyType(node);

    if (t == "FunctionDef") {
      const std::string name = pyStr(node, "name");
      if (!pyArr(node, "decorator_list").empty()) {
        markUnsupported(report_, "FunctionDef",
                        "decorated function '" + name +
                            "' (decorators are not in the v1 scope)");
        emitLine("function " + name + "() { throw new Error(" +
                 jsonString("IrohRedux: decorated function " + name) + "); }");
        return;
      }
      const Json& argsNode = node["args"];
      if (pyIsNode(argsNode["vararg"]) || pyIsNode(argsNode["kwarg"]) ||
          !pyArr(argsNode, "kwonlyargs").empty()) {
        markUnsupported(report_, "FunctionDef",
                        "function '" + name +
                            "' uses *args/**kwargs (not in the v1 scope)");
        emitLine("function " + name + "() { throw new Error(" +
                 jsonString("IrohRedux: *args/**kwargs") + "); }");
        return;
      }
      const Json::Array& positional = pyArr(argsNode, "args");
      const Json::Array& defaults = pyArr(argsNode, "defaults");
      size_t firstDefault = positional.size() - defaults.size();
      std::vector<std::string> params;
      for (size_t i = 0; i < positional.size(); ++i) {
        std::string p = pyStr(positional[i], "arg");
        if (i >= firstDefault) p += " = " + expr(defaults[i - firstDefault]);
        params.push_back(p);
      }
      emitLine("function " + name + "(" + join(params, ", ") + ") {");
      scopeStack_.push_back(Scope());
      emitBody(pyArr(node, "body"));
      scopeStack_.pop_back();
      emitLine("}");
      return;
    }
    if (t == "AsyncFunctionDef") {
      const std::string name = pyStr(node, "name");
      markUnsupported(report_, "AsyncFunctionDef",
                      "async function '" + name + "' (no async in v1)");
      emitLine("function " + name + "() { throw new Error(" +
               jsonString("IrohRedux: async function") + "); }");
      return;
    }
    if (t == "ClassDef") {
      const std::string name = pyStr(node, "name");
      markUnsupported(report_, "ClassDef",
                      "class '" + name + "' (no classes in v1)");
      emitLine("class " + name + " { constructor() { throw new Error(" +
               jsonString("IrohRedux: class " + name) + "); } }");
      return;
    }
    if (t == "Return") {
      emitLine(pyIsNode(node["value"]) ? "return " + expr(node["value"]) + ";"
                                        : "return;");
      return;
    }
    if (t == "Assign") {
      const Json::Array& targets = pyArr(node, "targets");
      if (targets.size() == 1) {
        assignTarget(targets[0], expr(node["value"]));
      } else {
        std::string value = expr(node["value"]);
        for (const Json& tg : targets) assignTarget(tg, value);
      }
      return;
    }
    if (t == "AnnAssign") {
      if (pyIsNode(node["value"]) || node["value"].is_number() ||
          node["value"].is_string() || node["value"].is_bool()) {
        assignTarget(node["target"], expr(node["value"]));
      } else if (pyType(node["target"]) == "Name") {
        const std::string id = pyStr(node["target"], "id");
        emitLine(declareName(id) + id + ";");
      } else {
        noteOnce("annassign",
                 "Annotation-only assignment ignored (types are not carried "
                 "into JS).");
      }
      return;
    }
    if (t == "AugAssign") {
      const std::string op = pyOpName(node["op"]);
      if (op == "FloorDiv") {
        std::string t1 = expr(node["target"]);
        std::string t2 = expr(node["target"]);
        std::string v = expr(node["value"]);
        emitLine(t1 + " = Math.floor(" + t2 + " / " + v + ");");
        return;
      }
      std::string jsOp;
      if (op == "Add") jsOp = "+=";
      else if (op == "Sub") jsOp = "-=";
      else if (op == "Mult") jsOp = "*=";
      else if (op == "Div") jsOp = "/=";
      else if (op == "Mod") jsOp = "%=";
      else if (op == "Pow") jsOp = "**=";
      else if (op == "BitAnd") jsOp = "&=";
      else if (op == "BitOr") jsOp = "|=";
      else if (op == "BitXor") jsOp = "^=";
      else if (op == "LShift") jsOp = "<<=";
      else if (op == "RShift") jsOp = ">>=";
      if (jsOp.empty()) {
        markUnsupported(report_, "AugAssign", "augmented assignment " + op);
        throwLine("augmented assignment " + op);
        return;
      }
      emitLine(expr(node["target"]) + " " + jsOp + " " + expr(node["value"]) + ";");
      return;
    }
    if (t == "Expr") {
      emitLine(expr(node["value"]) + ";");
      return;
    }
    if (t == "If") {
      emitLine("if (" + expr(node["test"]) + ") {");
      emitBody(pyArr(node, "body"));
      emitLine("}");
      const Json::Array& orelse = pyArr(node, "orelse");
      if (orelse.size() == 1 && pyType(orelse[0]) == "If") {
        lines_.back() = indentStr() + "} else if (" + expr(orelse[0]["test"]) + ") {";
        emitBody(pyArr(orelse[0], "body"));
        emitLine("}");
        const Json::Array& rest = pyArr(orelse[0], "orelse");
        if (!rest.empty()) {
          lines_.back() = indentStr() + "} else {";
          emitBody(rest);
          emitLine("}");
        }
      } else if (!orelse.empty()) {
        lines_.back() = indentStr() + "} else {";
        emitBody(orelse);
        emitLine("}");
      }
      return;
    }
    if (t == "For") {
      if (!pyArr(node, "orelse").empty()) {
        markUnsupported(report_, "For",
                        "for-else (the else runs only when the loop completes "
                        "without break)");
        throwLine("for-else");
        return;
      }
      if (isRangeCall(node["iter"])) {
        const Json::Array& rargs = pyArr(node["iter"], "args");
        std::string start = "0";
        std::string end;
        std::string step = "1";
        if (rargs.size() == 1) {
          end = expr(rargs[0]);
        } else if (rargs.size() == 2) {
          start = expr(rargs[0]);
          end = expr(rargs[1]);
        } else {
          start = expr(rargs[0]);
          end = expr(rargs[1]);
          step = expr(rargs[2]);
        }
        if (pyType(node["target"]) != "Name") {
          markUnsupported(report_, "For", "range() loop with non-name target");
          throwLine("range() target");
          return;
        }
        const std::string target = pyStr(node["target"], "id");
        noteOnce("range",
                 "range() loops translate to numeric for loops; Python's "
                 "range() semantics (half-open, step) are preserved.");
        emitLine("for (" + declareName(target) + target + " = " + start + "; " +
                 target + " < " + end + "; " + target + " += " + step + ") {");
        emitBody(pyArr(node, "body"));
        emitLine("}");
        return;
      }
      if (pyType(node["target"]) == "Name") {
        const std::string name = pyStr(node["target"], "id");
        std::string prefix = declareName(name);
        if (!prefix.empty()) emitLine("let " + name + ";");
        noteOnce("forscope",
                 "Python loop variables leak into the enclosing scope; the "
                 "translation declares them before the loop to match.");
        emitLine("for (" + name + " of " + expr(node["iter"]) + ") {");
        emitBody(pyArr(node, "body"));
        emitLine("}");
        return;
      }
      if (pyType(node["target"]) == "Tuple") {
        std::vector<std::string> names;
        for (const Json& el : pyArr(node["target"], "elts")) {
          if (pyType(el) != "Name") {
            markUnsupported(report_, "For", "for loop with non-name tuple target");
            throwLine("for tuple target");
            return;
          }
          names.push_back(pyStr(el, "id"));
        }
        emitLine("for (const [" + join(names, ", ") + "] of " +
                 expr(node["iter"]) + ") {");
        emitBody(pyArr(node, "body"));
        emitLine("}");
        return;
      }
      markUnsupported(report_, "For", "for loop with target " + pyType(node["target"]));
      throwLine("for target");
      return;
    }
    if (t == "While") {
      if (!pyArr(node, "orelse").empty()) {
        markUnsupported(report_, "While", "while-else");
        throwLine("while-else");
        return;
      }
      emitLine("while (" + expr(node["test"]) + ") {");
      emitBody(pyArr(node, "body"));
      emitLine("}");
      return;
    }
    if (t == "Break") {
      emitLine("break;");
      return;
    }
    if (t == "Continue") {
      emitLine("continue;");
      return;
    }
    if (t == "Pass") return;
    if (t == "Try") {
      if (!pyArr(node, "orelse").empty()) {
        markUnsupported(report_, "Try", "try-else");
        throwLine("try-else");
        return;
      }
      emitLine("try {");
      emitBody(pyArr(node, "body"));
      emitLine("}");
      for (const Json& h : pyArr(node, "handlers")) {
        const Json& htype = h["type"];
        bool isGeneric = !pyIsNode(htype) ||
                         (pyType(htype) == "Name" && pyStr(htype, "id") == "Exception");
        if (!isGeneric) {
          markUnsupported(report_, "Try",
                          "except for a specific error type (only bare "
                          "`except:` / `except Exception:` translate in v1)");
          emitLine("catch (e) {");
          indentLevel_ += 1;
          throwLine("specific except");
          indentLevel_ -= 1;
          emitLine("}");
          continue;
        }
        if (h["name"].is_string()) {
          emitLine("catch (" + h["name"].as_string() + ") {");
        } else {
          emitLine("catch (e) {");
        }
        emitBody(pyArr(h, "body"));
        emitLine("}");
      }
      if (!pyArr(node, "finalbody").empty()) {
        lines_.back() = indentStr() + "} finally {";
        emitBody(pyArr(node, "finalbody"));
        emitLine("}");
      }
      return;
    }
    if (t == "Raise") {
      if (!pyIsNode(node["exc"])) {
        markUnsupported(report_, "Raise", "bare raise");
        throwLine("bare raise");
        return;
      }
      const Json& exc = node["exc"];
      if (pyType(exc) == "Call" && pyType(exc["func"]) == "Name") {
        std::string arg = pyArr(exc, "args").empty()
                              ? "\"\""
                              : expr(pyArr(exc, "args")[0]);
        emitLine("throw new Error(" + arg + ");");
        return;
      }
      emitLine("throw " + expr(exc) + ";");
      return;
    }
    if (t == "Assert") {
      std::string msg;
      if (pyIsNode(node["msg"]) || node["msg"].is_string() ||
          node["msg"].is_number() || node["msg"].is_bool()) {
        msg = " + \": \" + " + expr(node["msg"]);
      }
      emitLine("if (!(" + expr(node["test"]) +
               ")) throw new Error(\"AssertionError\"" + msg + ");");
      return;
    }
    if (t == "Global") {
      for (const Json& n : pyArr(node, "names")) {
        if (n.is_string()) currentScope().globals.insert(n.as_string());
      }
      return;
    }
    if (t == "Nonlocal") {
      noteOnce("nonlocal",
               "nonlocal is treated like global (assignments go to the "
               "enclosing declaration, no `let`).");
      for (const Json& n : pyArr(node, "names")) {
        if (n.is_string()) currentScope().globals.insert(n.as_string());
      }
      return;
    }
    if (t == "Import" || t == "ImportFrom") {
      std::string what;
      if (t == "Import") {
        std::vector<std::string> names;
        for (const Json& a : pyArr(node, "names")) names.push_back(pyStr(a, "name"));
        what = join(names, ", ");
      } else {
        what = pyStr(node, "module") + " import ...";
      }
      markUnsupported(report_, t, "import '" + what + "' (imports do not translate in v1)");
      emitLine("// IrohRedux: import '" + what + "' is not translated (v1 has no imports).");
      return;
    }
    if (t == "Delete" || t == "With" || t == "AsyncFor" || t == "AsyncWith") {
      markUnsupported(report_, t, t + " is not in the v1 scope");
      throwLine(t);
      return;
    }
    markUnsupported(report_, t, "Python statement " + t + " is not in the v1 scope");
    throwLine(t);
  }
};

}  // namespace detail

// ------------------------------------------------------------------
// Driver (JS translateFromPython). A Python parse failure throws
// std::runtime_error out of this function, as the error escapes
// Iroh.translate in JS.
// ------------------------------------------------------------------

inline Result translate_py_to_js(const std::string& code) {
  Report report;
  report.ok = true;
  report.from = "python";
  report.to = "javascript";
  report.staticOnly = true;
  report.notes.push_back(
      "Static-only leg: there is no tracer for Python, so this translation "
      "uses the source alone — no runtime types, no branch evidence.");
  Json ast = detail::runPythonAst(code);
  detail::PyJSEmitter emitter(report);
  std::string out = emitter.run(ast);
  long stmtCount = static_cast<long>(detail::pyArr(ast, "body").size());
  report.clean.push_back(
      {"statements", stmtCount, "top-level statements translated"});
  Result r;
  r.code = out;
  r.report = report;
  return r;
}

}  // namespace translate
}  // namespace iroh
