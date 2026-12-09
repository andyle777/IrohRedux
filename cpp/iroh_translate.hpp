// IrohRedux translator — C++ port, slice 1: the C++ -> JavaScript
// leg of src/translate.js (static-only).
//
// The JS implementation is the reference. This header ports
// tokenizeCpp / makeCppParser / makeCppJSEmitter / translateFromCpp
// (src/translate.js lines ~2740-3733) behaviour-for-behaviour.
//
// Run 3 brought this port to parity with the CORRECTED JS oracle:
// the six divergences slice 1 originally replicated (inverted
// BIN_LEVELS precedence, the cout-flatten failure that followed,
// substr -> substring, uninitialised default vector/string
// bindings, tokenizer errors escaping the driver, suffixed number
// literals emitting as NaN) were fixed on the JS side first
// (commit c87f188) and are fixed here to match. The test file pins
// the corrected behaviour.
//
// The remaining legs (JS -> *, Python/IrohScript/BASIC -> JS) are
// not ported yet; see the run-2 report for the slice map.

#pragma once

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace iroh {
namespace translate {

// ------------------------------------------------------------------
// Report shape — the same fields the JS report carries for this leg
// (src/translate.js newReport; no `verify` block exists on the
// C++ -> JS leg).
// ------------------------------------------------------------------

struct CleanEntry {
  std::string construct;
  long count = 0;
  std::string detail;
};

struct UnsupportedEntry {
  std::string construct;
  std::string message;
};

struct Assumption {
  std::string what;
  std::string evidence;
};

// The verify block (JS-out legs only; the source legs never set
// it, exactly as in JS where only translateFromJS adds the field).
// ran is tri-state in JS (true / false / null): hasRun separates
// null from false.
struct Verify {
  bool attempted = false;
  bool hasRun = false;  // false => ran: null in JS
  bool ran = false;
  bool hasReason = false;
  std::string reason;
  bool hasInterpreter = false;
  std::string interpreter;
  bool hasExit = false;
  long exitCode = 0;
  bool hasStderr = false;
  std::string stderrText;
};

struct Report {
  bool ok = true;
  std::string from;
  std::string to;
  bool staticOnly = false;
  std::vector<CleanEntry> clean;
  std::vector<Assumption> assumptions;
  std::vector<UnsupportedEntry> unsupported;
  std::vector<std::string> notes;
  bool hasVerify = false;
  Verify verify;
};

struct Result {
  std::string code;
  Report report;
};

// The JS CppParseError. Thrown by the tokenizer and the parser;
// the driver catches both and returns the graceful fallback,
// exactly as translateFromCpp does in JS.
class CppParseError : public std::runtime_error {
 public:
  explicit CppParseError(const std::string& message) : std::runtime_error(message) {}
};

namespace detail {

// JSON.stringify for the byte strings this leg emits: short escapes
// for the named control characters, \u00XX for the rest below 0x20,
// everything else passed through (the JS strings here are the
// tokenizer's decoded values; UTF-8 bytes pass through unchanged,
// as they do through JSON.stringify).
inline std::string jsonString(const std::string& s) {
  std::string out = "\"";
  for (unsigned char c : s) {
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
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  out += "\"";
  return out;
}

// JS Number(tokenText): the whole token must parse, so a malformed
// token (e.g. doubled dots) yields NaN exactly as in JS. Suffix
// letters never reach this function — the tokenizer excludes them
// from the token text.
inline double jsNumberFromToken(const std::string& text) {
  if (text.empty()) return std::numeric_limits<double>::quiet_NaN();
  char* end = nullptr;
  double v = std::strtod(text.c_str(), &end);
  if (end != text.c_str() + text.size()) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  return v;
}

// JS String(number) (ECMAScript Number::toString, radix 10), built
// on std::to_chars' shortest round-trip digits.
inline std::string jsNumberToString(double v) {
  if (std::isnan(v)) return "NaN";
  if (std::isinf(v)) return v < 0 ? "-Infinity" : "Infinity";
  if (v == 0) return "0";  // String(-0) is "0" too
  std::string sign;
  double a = v;
  if (a < 0) {
    sign = "-";
    a = -a;
  }
  char buf[64];
  auto res = std::to_chars(buf, buf + sizeof(buf), a, std::chars_format::scientific);
  std::string sci(buf, res.ptr);  // d[.ddd]e±XX, shortest digits
  size_t epos = sci.find('e');
  std::string mant = sci.substr(0, epos);
  long exp10 = std::stol(sci.substr(epos + 1));
  std::string digits;
  for (char c : mant) {
    if (c != '.') digits += c;
  }
  long n = static_cast<long>(digits.size());
  long pointPos = exp10 + 1;  // digits before the point in fixed notation
  std::string out;
  if (pointPos >= n && pointPos <= 21) {
    out = digits + std::string(static_cast<size_t>(pointPos - n), '0');
  } else if (pointPos > 0 && pointPos <= 21) {
    out = digits.substr(0, static_cast<size_t>(pointPos)) + "." +
          digits.substr(static_cast<size_t>(pointPos));
  } else if (pointPos > -6 && pointPos <= 0) {
    out = "0." + std::string(static_cast<size_t>(-pointPos), '0') + digits;
  } else {
    std::string m = digits.substr(0, 1);
    if (n > 1) m += "." + digits.substr(1);
    long e = pointPos - 1;
    out = m + "e" + (e >= 0 ? "+" : "-") +
          std::to_string(e >= 0 ? e : -e);
  }
  return sign + out;
}

inline void markUnsupported(Report& report, const std::string& construct,
                            const std::string& message) {
  report.ok = false;
  report.unsupported.push_back({construct, message});
}

// ------------------------------------------------------------------
// AST — mirrors the Acorn-like node objects the JS parser builds.
// Only the fields this leg reads are carried.
// ------------------------------------------------------------------

struct Ast {
  std::string type;
  // Literal
  enum class Lit { None, Null, Bool, Number, String } lit = Lit::None;
  bool boolValue = false;
  double numValue = 0;
  std::string strValue;
  // Identifier / member property / function & declarator id
  std::string name;
  // Binary / unary / update / assignment operator
  std::string op;
  std::string cppType;    // VariableDeclaration / declarator
  std::string cppReturn;  // FunctionDeclaration
  std::string kind;       // VariableDeclaration ("let", as in JS)
  bool computed = false;  // MemberExpression
  bool prefix = false;    // Update/Unary
  // CatchClause
  bool hasParam = false;
  std::string paramName;
  // Links
  std::shared_ptr<Ast> left, right, test, consequent, alternate;
  std::shared_ptr<Ast> init, update, argument, object, property;
  std::shared_ptr<Ast> callee, expr, bodyNode, handler, discriminant;
  // Lists
  std::vector<std::shared_ptr<Ast>> arguments, elements, expressions;
  std::vector<std::shared_ptr<Ast>> body, cases, declarations;
  struct Param {
    std::string name;
    std::string cppType;
    std::shared_ptr<Ast> def;
  };
  std::vector<Param> params;
  // Program
  std::vector<std::string> includes;
};

using AstPtr = std::shared_ptr<Ast>;

inline AstPtr mk(const std::string& type) {
  auto a = std::make_shared<Ast>();
  a->type = type;
  return a;
}

inline AstPtr literalNumber(double v) {
  auto a = mk("Literal");
  a->lit = Ast::Lit::Number;
  a->numValue = v;
  return a;
}
inline AstPtr literalString(const std::string& v) {
  auto a = mk("Literal");
  a->lit = Ast::Lit::String;
  a->strValue = v;
  return a;
}
inline AstPtr literalBool(bool v) {
  auto a = mk("Literal");
  a->lit = Ast::Lit::Bool;
  a->boolValue = v;
  return a;
}
inline AstPtr literalNull() {
  auto a = mk("Literal");
  a->lit = Ast::Lit::Null;
  return a;
}
inline AstPtr identifier(const std::string& name) {
  auto a = mk("Identifier");
  a->name = name;
  return a;
}

// ------------------------------------------------------------------
// Tokenizer (JS tokenizeCpp)
// ------------------------------------------------------------------

struct Token {
  std::string type;  // number | ident | string | char | punct | eof
  std::string value;
};

struct Scanned {
  std::vector<Token> tokens;
  std::vector<std::string> includes;
};

inline bool isDigitC(char c) { return c >= '0' && c <= '9'; }
inline bool isIdentStartC(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
inline bool isIdentCharC(char c) { return isIdentStartC(c) || isDigitC(c); }

inline std::string trimStr(const std::string& s) {
  size_t b = s.find_first_not_of(" \t\r\n");
  if (b == std::string::npos) return "";
  size_t e = s.find_last_not_of(" \t\r\n");
  return s.substr(b, e - b + 1);
}

inline Scanned tokenizeCpp(const std::string& code) {
  static const std::vector<std::string> MULTI = {
      "<<=", ">>=", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||",
      "++", "--", "+=", "-=", "*=", "/=", "%=", "->", "::"};
  Scanned out;
  size_t ii = 0;
  auto at = [&](size_t k) -> char { return k < code.size() ? code[k] : '\0'; };
  while (ii < code.size()) {
    char c = code[ii];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      ii += 1;
      continue;
    }
    if (c == '/' && at(ii + 1) == '/') {
      while (ii < code.size() && code[ii] != '\n') ii += 1;
      continue;
    }
    if (c == '/' && at(ii + 1) == '*') {
      size_t end = code.find("*/", ii + 2);
      if (end == std::string::npos) throw CppParseError("unterminated block comment");
      ii = end + 2;
      continue;
    }
    if (c == '#') {
      size_t start = ii;
      while (ii < code.size() && code[ii] != '\n') ii += 1;
      std::string line = trimStr(code.substr(start, ii - start));
      if (line.rfind("#include", 0) == 0) out.includes.push_back(line);
      continue;
    }
    if (isDigitC(c) || (c == '.' && isDigitC(at(ii + 1)))) {
      size_t start = ii;
      while (ii < code.size() && (isDigitC(code[ii]) || code[ii] == '.')) ii += 1;
      if (at(ii) == 'e' || at(ii) == 'E') {
        ii += 1;
        if (at(ii) == '+' || at(ii) == '-') ii += 1;
        while (ii < code.size() && isDigitC(code[ii])) ii += 1;
      }
      // Suffixes (f, u, l, ll) are consumed but excluded from the
      // token text, as in JS — Number("10u") would be NaN.
      size_t numEnd = ii;
      while (ii < code.size() &&
             (code[ii] == 'f' || code[ii] == 'F' || code[ii] == 'u' ||
              code[ii] == 'U' || code[ii] == 'l' || code[ii] == 'L')) {
        ii += 1;
      }
      out.tokens.push_back({"number", code.substr(start, numEnd - start)});
      continue;
    }
    if (isIdentStartC(c)) {
      size_t start = ii;
      while (ii < code.size() && isIdentCharC(code[ii])) ii += 1;
      out.tokens.push_back({"ident", code.substr(start, ii - start)});
      continue;
    }
    if (c == '"') {
      ii += 1;
      std::string value;
      bool closed = false;
      while (ii < code.size()) {
        char ch = code[ii];
        if (ch == '\\') {
          bool hasEsc = ii + 1 < code.size();
          char esc = hasEsc ? code[ii + 1] : '\0';
          if (esc == 'n') value += '\n';
          else if (esc == 't') value += '\t';
          else if (esc == 'r') value += '\r';
          else if (esc == '"') value += '"';
          else if (esc == '\\') value += '\\';
          else if (esc == '0') value += '\0';
          else if (hasEsc) value += esc;
          ii += 2;
          continue;
        }
        if (ch == '"') {
          ii += 1;
          closed = true;
          break;
        }
        if (ch == '\n') break;
        value += ch;
        ii += 1;
      }
      if (!closed) throw CppParseError("unterminated string literal");
      out.tokens.push_back({"string", value});
      continue;
    }
    if (c == '\'') {
      ii += 1;
      std::string value;
      bool closed = false;
      while (ii < code.size()) {
        char ch = code[ii];
        if (ch == '\\') {
          bool hasEsc = ii + 1 < code.size();
          char esc = hasEsc ? code[ii + 1] : '\0';
          if (esc == 'n') value += '\n';
          else if (esc == 't') value += '\t';
          else if (esc == '\'') value += '\'';
          else if (esc == '\\') value += '\\';
          else if (esc == '0') value += '\0';
          else if (hasEsc) value += esc;
          ii += 2;
          continue;
        }
        if (ch == '\'') {
          ii += 1;
          closed = true;
          break;
        }
        if (ch == '\n') break;
        value += ch;
        ii += 1;
      }
      if (!closed) throw CppParseError("unterminated character literal");
      if (value.size() != 1) {
        throw CppParseError("multi-character literal is not in the v1 subset");
      }
      out.tokens.push_back({"char", value});
      continue;
    }
    bool matched = false;
    for (const std::string& p : MULTI) {
      if (code.compare(ii, p.size(), p) == 0) {
        out.tokens.push_back({"punct", p});
        ii += p.size();
        matched = true;
        break;
      }
    }
    if (matched) continue;
    out.tokens.push_back({"punct", std::string(1, c)});
    ii += 1;
  }
  out.tokens.push_back({"eof", ""});
  return out;
}

// ------------------------------------------------------------------
// Parser (JS makeCppParser) — scoped subset, Acorn-like AST.
// ------------------------------------------------------------------

class CppParser {
 public:
  explicit CppParser(const std::string& code) {
    Scanned scanned = tokenizeCpp(code);  // may throw, as in JS
    tokens_ = scanned.tokens;
    includes_ = scanned.includes;
  }

  AstPtr parseProgram() {
    auto prog = mk("Program");
    prog->includes = includes_;
    while (peek().type != "eof") {
      if (isIdent("using")) {
        while (!isPunct(";")) {
          if (peek().type == "eof") {
            throw CppParseError("unterminated using declaration");
          }
          next();
        }
        expectPunct(";");
        continue;
      }
      prog->body.push_back(parseFunctionOrDecl());
    }
    return prog;
  }

 private:
  std::vector<Token> tokens_;
  std::vector<std::string> includes_;
  size_t pos_ = 0;

  const Token& peek(size_t k = 0) const {
    size_t idx = pos_ + k;
    if (idx >= tokens_.size()) idx = tokens_.size() - 1;
    return tokens_[idx];
  }
  Token next() {
    Token t = tokens_[pos_];
    if (pos_ < tokens_.size() - 1) pos_ += 1;
    return t;
  }
  bool isPunct(const std::string& v) const {
    return peek().type == "punct" && peek().value == v;
  }
  bool isIdent() const { return peek().type == "ident"; }
  bool isIdent(const std::string& v) const {
    return peek().type == "ident" && peek().value == v;
  }
  void expectPunct(const std::string& v) {
    if (!isPunct(v)) {
      throw CppParseError("expected '" + v + "' but found '" + peek().value + "'");
    }
    next();
  }
  std::string expectIdent(const std::string& what) {
    if (peek().type != "ident") {
      throw CppParseError("expected " + what + " but found '" + peek().value + "'");
    }
    return next().value;
  }

  // JS parseType: returns nullopt when this is not a type.
  std::optional<std::string> parseType() {
    const Token& t = peek();
    if (t.type != "ident") return std::nullopt;
    std::string base = t.value;
    if (base == "const" || base == "static" || base == "unsigned" ||
        base == "signed") {
      next();
      auto inner = parseType();
      if (!inner) {
        throw CppParseError("expected a type after '" + base + "'");
      }
      return inner;  // qualifiers are dropped
    }
    std::optional<std::string> result;
    if (base == "auto" || base == "void" || base == "int" || base == "long" ||
        base == "short" || base == "double" || base == "float" ||
        base == "bool" || base == "char" || base == "size_t") {
      next();
      if (base == "long" || base == "short" || base == "size_t") {
        result = "int";
      } else if (base == "float") {
        result = "double";
      } else {
        result = base;
      }
    } else if (base == "string") {
      next();
      result = "std::string";
    } else if (base == "std") {
      next();
      if (!isPunct("::")) throw CppParseError("expected '::' after std");
      next();
      std::string name = expectIdent("a std:: type name");
      if (name == "string") {
        result = "std::string";
      } else if (name == "exception") {
        result = "std::exception";
      } else if (name == "vector") {
        if (!isPunct("<")) throw CppParseError("expected '<' after std::vector");
        next();
        auto inner = parseType();
        if (!inner) {
          throw CppParseError("expected an element type in std::vector<...>");
        }
        expectPunct(">");
        result = "std::vector<" + *inner + ">";
      } else {
        throw CppParseError("std::" + name + " is not in the v1 subset");
      }
    } else if (base == "vector") {
      next();
      if (!isPunct("<")) throw CppParseError("expected '<' after vector");
      next();
      auto inner = parseType();
      if (!inner) {
        throw CppParseError("expected an element type in vector<...>");
      }
      expectPunct(">");
      result = "std::vector<" + *inner + ">";
    } else {
      return std::nullopt;
    }
    while (isPunct("&") || isPunct("*")) next();
    return result;
  }

  std::optional<std::string> tryParseType() {
    size_t saved = pos_;
    try {
      return parseType();
    } catch (const CppParseError&) {
      pos_ = saved;
      return std::nullopt;
    }
  }

  std::string parseQualifiedName() {
    std::string name = expectIdent("identifier");
    while (isPunct("::")) {
      next();
      name += "::" + expectIdent("identifier");
    }
    return name;
  }

  AstPtr parsePrimary() {
    const Token& t = peek();
    if (t.type == "number") {
      std::string text = t.value;
      next();
      return literalNumber(jsNumberFromToken(text));
    }
    if (t.type == "string") {
      std::string v = t.value;
      next();
      return literalString(v);
    }
    if (t.type == "char") {
      std::string v = t.value;
      next();
      return literalString(v);
    }
    if (t.type == "ident") {
      if (t.value == "true") {
        next();
        return literalBool(true);
      }
      if (t.value == "false") {
        next();
        return literalBool(false);
      }
      if (t.value == "nullptr") {
        next();
        return literalNull();
      }
      if (t.value == "new") {
        throw CppParseError("'new' is not in the v1 subset");
      }
      std::string name = parseQualifiedName();
      if (isPunct("(")) {
        next();
        auto call = mk("CallExpression");
        call->callee = identifier(name);
        if (!isPunct(")")) {
          call->arguments.push_back(parseAssignment());
          while (isPunct(",")) {
            next();
            call->arguments.push_back(parseAssignment());
          }
        }
        expectPunct(")");
        return call;
      }
      return identifier(name);
    }
    if (isPunct("(")) {
      next();
      auto e = parseExpression();
      expectPunct(")");
      return e;
    }
    if (isPunct("{")) {
      next();
      auto arr = mk("ArrayExpression");
      if (!isPunct("}")) {
        arr->elements.push_back(parseAssignment());
        while (isPunct(",")) {
          next();
          if (isPunct("}")) break;
          arr->elements.push_back(parseAssignment());
        }
      }
      expectPunct("}");
      return arr;
    }
    throw CppParseError("unexpected token '" + t.value + "' in expression");
  }

  AstPtr parsePostfix() {
    auto e = parsePrimary();
    while (true) {
      if (isPunct(".")) {
        next();
        std::string prop = expectIdent("a member name");
        if (isPunct("(")) {
          next();
          auto call = mk("CallExpression");
          auto mem = mk("MemberExpression");
          mem->object = e;
          mem->property = identifier(prop);
          mem->computed = false;
          call->callee = mem;
          if (!isPunct(")")) {
            call->arguments.push_back(parseAssignment());
            while (isPunct(",")) {
              next();
              call->arguments.push_back(parseAssignment());
            }
          }
          expectPunct(")");
          e = call;
          continue;
        }
        auto mem = mk("MemberExpression");
        mem->object = e;
        mem->property = identifier(prop);
        mem->computed = false;
        e = mem;
        continue;
      }
      if (isPunct("[")) {
        next();
        auto idx = parseExpression();
        expectPunct("]");
        auto mem = mk("MemberExpression");
        mem->object = e;
        mem->property = idx;
        mem->computed = true;
        e = mem;
        continue;
      }
      if (isPunct("++") || isPunct("--")) {
        std::string op = next().value;
        auto upd = mk("UpdateExpression");
        upd->op = op;
        upd->argument = e;
        upd->prefix = false;
        e = upd;
        continue;
      }
      break;
    }
    return e;
  }

  AstPtr parseUnary() {
    if (isPunct("-") || isPunct("+") || isPunct("!") || isPunct("~")) {
      std::string op = next().value;
      auto u = mk("UnaryExpression");
      u->op = op;
      u->argument = parseUnary();
      u->prefix = true;
      return u;
    }
    if (isPunct("++") || isPunct("--")) {
      std::string op = next().value;
      auto u = mk("UpdateExpression");
      u->op = op;
      u->argument = parseUnary();
      u->prefix = true;
      return u;
    }
    if (isIdent("sizeof")) {
      throw CppParseError("sizeof is not in the v1 subset");
    }
    return parsePostfix();
  }

  AstPtr parseBinary(int level) {
    // Loosest-binding first, as in JS: parseBinary(0) is the
    // outermost level, matching C++ precedence.
    static const std::vector<std::vector<std::string>> LEVELS = {
        {"||"}, {"&&"}, {"|"}, {"^"}, {"&"}, {"==", "!="},
        {"<", "<=", ">", ">="}, {"<<", ">>"}, {"+", "-"}, {"*", "/", "%"}};
    if (level >= static_cast<int>(LEVELS.size())) return parseUnary();
    auto left = parseBinary(level + 1);
    const auto& ops = LEVELS[static_cast<size_t>(level)];
    while (peek().type == "punct") {
      bool inOps = false;
      for (const std::string& o : ops) {
        if (o == peek().value) inOps = true;
      }
      if (!inOps) break;
      std::string op = next().value;
      auto right = parseBinary(level + 1);
      auto bin = mk("BinaryExpression");
      bin->op = op;
      bin->left = left;
      bin->right = right;
      left = bin;
    }
    return left;
  }

  AstPtr parseTernary() {
    auto e = parseBinary(0);
    if (isPunct("?")) {
      next();
      auto consequent = parseExpression();
      expectPunct(":");
      auto alternate = parseTernary();
      auto cond = mk("ConditionalExpression");
      cond->test = e;
      cond->consequent = consequent;
      cond->alternate = alternate;
      return cond;
    }
    return e;
  }

  AstPtr parseAssignment() {
    auto e = parseTernary();
    static const std::vector<std::string> ASSIGN_OPS = {
        "=", "+=", "-=", "*=", "/=", "%=", "<<=", ">>=", "&=", "|=", "^="};
    if (peek().type == "punct") {
      for (const std::string& o : ASSIGN_OPS) {
        if (o == peek().value) {
          std::string op = next().value;
          auto right = parseAssignment();
          auto asg = mk("AssignmentExpression");
          asg->op = op;
          asg->left = e;
          asg->right = right;
          return asg;
        }
      }
    }
    return e;
  }

  AstPtr parseExpression() {
    auto first = parseAssignment();
    if (!isPunct(",")) return first;
    auto seq = mk("SequenceExpression");
    seq->expressions.push_back(first);
    while (isPunct(",")) {
      next();
      seq->expressions.push_back(parseAssignment());
    }
    return seq;
  }

  AstPtr parseBlock() {
    expectPunct("{");
    auto block = mk("BlockStatement");
    while (!isPunct("}")) {
      if (peek().type == "eof") throw CppParseError("unterminated block");
      block->body.push_back(parseStatement());
    }
    expectPunct("}");
    return block;
  }

  AstPtr parseVarDeclRest(const std::string& firstType,
                          const std::string& firstName) {
    auto decl = mk("VariableDeclaration");
    decl->kind = "let";
    decl->cppType = firstType;
    auto d0 = mk("VariableDeclarator");
    d0->name = firstName;
    if (isPunct("=")) {
      next();
      d0->init = parseExpression();
    }
    decl->declarations.push_back(d0);
    while (isPunct(",")) {
      next();
      std::string name = expectIdent("a variable name");
      auto d = mk("VariableDeclarator");
      d->name = name;
      if (isPunct("=")) {
        next();
        d->init = parseExpression();
      }
      decl->declarations.push_back(d);
    }
    expectPunct(";");
    return decl;
  }

  AstPtr parseStatement() {
    if (isPunct("{")) return parseBlock();
    if (isPunct(";")) {
      next();
      return mk("EmptyStatement");
    }
    if (isIdent("if")) {
      next();
      expectPunct("(");
      auto test = parseExpression();
      expectPunct(")");
      auto consequent = parseStatement();
      AstPtr alternate;
      if (isIdent("else")) {
        next();
        alternate = parseStatement();
      }
      auto node = mk("IfStatement");
      node->test = test;
      node->consequent = consequent;
      node->alternate = alternate;
      return node;
    }
    if (isIdent("for")) {
      next();
      expectPunct("(");
      size_t saved = pos_;
      auto rangeType = tryParseType();
      if (rangeType && peek().type == "ident" && peek(1).value == ":") {
        std::string name = next().value;
        next();  // ':'
        auto right = parseAssignment();
        expectPunct(")");
        auto body = parseStatement();
        auto left = mk("VariableDeclaration");
        left->kind = "let";
        auto d = mk("VariableDeclarator");
        d->name = name;
        left->declarations.push_back(d);
        auto node = mk("ForOfStatement");
        node->left = left;
        node->right = right;
        node->bodyNode = body;
        return node;
      }
      pos_ = saved;
      AstPtr init;
      if (!isPunct(";")) {
        auto it = tryParseType();
        if (it) {
          std::string name = expectIdent("a loop variable name");
          auto decl = mk("VariableDeclaration");
          decl->kind = "let";
          auto d = mk("VariableDeclarator");
          d->name = name;
          if (isPunct("=")) {
            next();
            d->init = parseExpression();
          }
          decl->declarations.push_back(d);
          init = decl;
        } else {
          init = parseExpression();
        }
      }
      expectPunct(";");
      AstPtr test;
      if (!isPunct(";")) test = parseExpression();
      expectPunct(";");
      AstPtr update;
      if (!isPunct(")")) update = parseExpression();
      expectPunct(")");
      auto body = parseStatement();
      auto node = mk("ForStatement");
      node->init = init;
      node->test = test;
      node->update = update;
      node->bodyNode = body;
      return node;
    }
    if (isIdent("while")) {
      next();
      expectPunct("(");
      auto test = parseExpression();
      expectPunct(")");
      auto node = mk("WhileStatement");
      node->test = test;
      node->bodyNode = parseStatement();
      return node;
    }
    if (isIdent("do")) {
      next();
      auto body = parseStatement();
      if (!isIdent("while")) {
        throw CppParseError("expected 'while' after do-while body");
      }
      next();
      expectPunct("(");
      auto test = parseExpression();
      expectPunct(")");
      expectPunct(";");
      auto node = mk("DoWhileStatement");
      node->test = test;
      node->bodyNode = body;
      return node;
    }
    if (isIdent("return")) {
      next();
      auto node = mk("ReturnStatement");
      if (!isPunct(";")) node->argument = parseExpression();
      expectPunct(";");
      return node;
    }
    if (isIdent("break")) {
      next();
      expectPunct(";");
      return mk("BreakStatement");
    }
    if (isIdent("continue")) {
      next();
      expectPunct(";");
      return mk("ContinueStatement");
    }
    if (isIdent("switch")) {
      next();
      expectPunct("(");
      auto discriminant = parseExpression();
      expectPunct(")");
      expectPunct("{");
      auto node = mk("SwitchStatement");
      node->discriminant = discriminant;
      while (!isPunct("}")) {
        if (peek().type == "eof") throw CppParseError("unterminated switch");
        auto kase = mk("SwitchCase");
        if (isIdent("case")) {
          next();
          kase->test = parseAssignment();
        } else if (isIdent("default")) {
          next();
        } else {
          throw CppParseError("expected 'case' or 'default' in switch, found '" +
                              peek().value + "'");
        }
        expectPunct(":");
        while (!isPunct("}") && !isIdent("case") && !isIdent("default")) {
          kase->body.push_back(parseStatement());
        }
        node->cases.push_back(kase);
      }
      expectPunct("}");
      return node;
    }
    if (isIdent("try")) {
      next();
      auto block = parseBlock();
      AstPtr handler;
      if (isIdent("catch")) {
        next();
        expectPunct("(");
        auto clause = mk("CatchClause");
        auto ctype = parseType();  // throws when absent, as in JS
        (void)ctype;
        if (isPunct(".")) {
          next();
          expectPunct(".");
          expectPunct(".");
        } else if (peek().type == "ident") {
          clause->hasParam = true;
          clause->paramName = next().value;
        }
        expectPunct(")");
        clause->bodyNode = parseBlock();
        handler = clause;
      }
      if (isIdent("finally")) throw CppParseError("C++ has no finally");
      if (!handler) {
        throw CppParseError("try without catch is not in the v1 subset");
      }
      auto node = mk("TryStatement");
      node->bodyNode = block;
      node->handler = handler;
      return node;
    }
    if (isIdent("throw")) {
      next();
      auto node = mk("ThrowStatement");
      node->argument = parseExpression();
      expectPunct(";");
      return node;
    }
    if (isIdent("using")) {
      next();
      while (!isPunct(";")) {
        if (peek().type == "eof") {
          throw CppParseError("unterminated using declaration");
        }
        next();
      }
      expectPunct(";");
      return mk("EmptyStatement");
    }
    // Variable declaration: `type name ... ;`
    static const std::vector<std::string> KEYWORDS = {
        "auto", "void", "int", "long", "short", "double", "float", "bool",
        "char", "string", "unsigned", "signed", "const", "static", "size_t",
        "vector", "std"};
    size_t saved = pos_;
    auto ty = tryParseType();
    if (ty && peek().type == "ident") {
      bool isKeyword = false;
      for (const std::string& k : KEYWORDS) {
        if (k == peek().value) isKeyword = true;
      }
      if (!isKeyword) {
        std::string name = next().value;
        if (isPunct("(")) {
          throw CppParseError(
              "function declaration inside a body is not in the v1 subset");
        }
        return parseVarDeclRest(*ty, name);
      }
    }
    pos_ = saved;
    auto e = parseExpression();
    expectPunct(";");
    auto node = mk("ExpressionStatement");
    node->expr = e;
    return node;
  }

  AstPtr parseFunctionOrDecl() {
    auto ty = tryParseType();
    if (!ty) {
      throw CppParseError("expected a type at the top level, found '" +
                          peek().value + "'");
    }
    std::string name = expectIdent("a function or variable name");
    if (isPunct("(")) {
      next();
      auto fn = mk("FunctionDeclaration");
      fn->name = name;
      fn->cppReturn = *ty;
      if (!isPunct(")")) {
        while (true) {
          auto ptype = parseType();
          if (!ptype) {
            throw CppParseError("expected a parameter type in '" + name + "'");
          }
          if (isPunct(".")) {
            next();
            expectPunct(".");
            expectPunct(".");
            throw CppParseError("variadic parameters are not in the v1 subset");
          }
          std::string pname = expectIdent("a parameter name");
          AstPtr def;
          if (isPunct("=")) {
            next();
            def = parseAssignment();
          }
          fn->params.push_back({pname, *ptype, def});
          if (isPunct(",")) {
            next();
            continue;
          }
          break;
        }
      }
      expectPunct(")");
      fn->bodyNode = parseBlock();
      return fn;
    }
    return parseVarDeclRest(*ty, name);
  }
};

// ------------------------------------------------------------------
// Emitter (JS makeCppJSEmitter) — C++ AST -> JavaScript text.
// ------------------------------------------------------------------

class CppJSEmitter {
 public:
  explicit CppJSEmitter(Report& report) : report_(report) {}

  std::string run(const AstPtr& ast) {
    for (const auto& item : ast->body) {
      if (item->type == "FunctionDeclaration" && item->name == "main") {
        noteOnce("main",
                 "int main() is unwrapped: its body becomes the top-level "
                 "program (its `return` is dropped).");
        for (const auto& s : item->bodyNode->body) {
          if (s->type == "ReturnStatement") continue;
          stmt(s);
        }
        continue;
      }
      stmt(item);
    }
    std::string out;
    for (size_t i = 0; i < lines_.size(); ++i) {
      if (i) out += "\n";
      out += lines_[i];
    }
    out += "\n";
    return out;
  }

 private:
  Report& report_;
  std::vector<std::string> lines_;
  int indentLevel_ = 0;
  std::set<std::string> declared_;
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

  std::string stubExpr(const std::string& detailMsg) {
    markUnsupported(report_, "Unsupported", detailMsg);
    return "(function() { throw new Error(" +
           jsonString("IrohRedux: " + detailMsg) + "); })()";
  }
  void unsupportedStmt(const std::string& detailMsg) {
    markUnsupported(report_, "Unsupported", detailMsg);
    emitLine("throw new Error(" + jsonString("IrohRedux: " + detailMsg) + ");");
  }

  // [parts] if `node` is a `<<` chain rooted at cout, else nullopt.
  // std::endl / std::boolalpha parts are dropped.
  std::optional<std::vector<AstPtr>> flattenCout(const AstPtr& node) {
    std::vector<AstPtr> parts;
    AstPtr cur = node;
    while (cur->type == "BinaryExpression" && cur->op == "<<") {
      AstPtr right = cur->right;
      if (right->type == "Identifier" &&
          (right->name == "std::endl" || right->name == "endl" ||
           right->name == "std::boolalpha")) {
        cur = cur->left;
        continue;
      }
      parts.insert(parts.begin(), right);
      cur = cur->left;
    }
    if (cur->type == "Identifier" &&
        (cur->name == "std::cout" || cur->name == "cout")) {
      return parts;
    }
    return std::nullopt;
  }

  std::string expr(const AstPtr& node) {
    if (!node) return stubExpr("missing expression in C++ source");
    const std::string& type = node->type;
    if (type == "Literal") {
      switch (node->lit) {
        case Ast::Lit::Null: return "null";
        case Ast::Lit::String: return jsonString(node->strValue);
        case Ast::Lit::Bool: return node->boolValue ? "true" : "false";
        case Ast::Lit::Number: return jsNumberToString(node->numValue);
        default: return stubExpr("missing expression in C++ source");
      }
    }
    if (type == "Identifier") {
      if (node->name == "std::endl" || node->name == "endl") {
        return stubExpr("std::endl outside a cout chain");
      }
      if (node->name == "std::cin" || node->name == "cin") {
        return stubExpr("std::cin (input is not in the v1 scope)");
      }
      return node->name;
    }
    if (type == "ArrayExpression") {
      std::string out = "[";
      for (size_t i = 0; i < node->elements.size(); ++i) {
        if (i) out += ", ";
        out += expr(node->elements[i]);
      }
      out += "]";
      return out;
    }
    if (type == "BinaryExpression") {
      std::string l = expr(node->left);
      std::string r = expr(node->right);
      if (node->op == "<<" || node->op == ">>") {
        return stubExpr("stream operator '" + node->op +
                        "' outside a cout chain (std::cin is not in the v1 scope)");
      }
      return "(" + l + " " + node->op + " " + r + ")";
    }
    if (type == "UnaryExpression") {
      return "(" + node->op + expr(node->argument) + ")";
    }
    if (type == "UpdateExpression") {
      std::string a = expr(node->argument);
      return node->prefix ? "(" + node->op + a + ")" : "(" + a + node->op + ")";
    }
    if (type == "AssignmentExpression") {
      return expr(node->left) + " " + node->op + " " + expr(node->right);
    }
    if (type == "ConditionalExpression") {
      return "(" + expr(node->test) + " ? " + expr(node->consequent) + " : " +
             expr(node->alternate) + ")";
    }
    if (type == "MemberExpression") {
      std::string obj = expr(node->object);
      if (!node->computed && node->property->name == "size") return obj + ".length";
      if (!node->computed) return obj + "." + node->property->name;
      return obj + "[" + expr(node->property) + "]";
    }
    if (type == "CallExpression") {
      AstPtr callee = node->callee;
      std::vector<std::string> args;
      for (const auto& a : node->arguments) args.push_back(expr(a));
      auto argOr = [&](size_t i) -> std::string {
        return i < args.size() ? args[i] : "undefined";
      };
      auto joinArgs = [&]() {
        std::string s;
        for (size_t i = 0; i < args.size(); ++i) {
          if (i) s += ", ";
          s += args[i];
        }
        return s;
      };
      if (callee->type == "Identifier") {
        const std::string& cn = callee->name;
        if (cn == "std::pow") return "(" + argOr(0) + " ** " + argOr(1) + ")";
        if (cn == "std::to_string") return "String(" + argOr(0) + ")";
        if (cn == "std::stoi") return "parseInt(" + argOr(0) + ", 10)";
        if (cn == "std::stod" || cn == "std::stof") return "parseFloat(" + argOr(0) + ")";
        if (cn == "std::string") return argOr(0);
        if (cn == "std::abs") return "Math.abs(" + argOr(0) + ")";
        if (cn == "std::sqrt") return "Math.sqrt(" + argOr(0) + ")";
        if (cn == "std::max") return "Math.max(" + joinArgs() + ")";
        if (cn == "std::min") return "Math.min(" + joinArgs() + ")";
        if (cn == "std::runtime_error" || cn == "std::logic_error" ||
            cn == "std::invalid_argument" || cn == "std::out_of_range") {
          return argOr(0);
        }
        return cn + "(" + joinArgs() + ")";
      }
      if (callee->type == "MemberExpression" && !callee->computed) {
        std::string obj = expr(callee->object);
        const std::string& method = callee->property->name;
        if (method == "push_back") return obj + ".push(" + joinArgs() + ")";
        if (method == "size") return obj + ".length";
        // C++ substr(pos, len) takes a length; JS substring takes
        // an end index. substr() matches, as in the JS emitter.
        if (method == "substr") return obj + ".substr(" + joinArgs() + ")";
        return obj + "." + method + "(" + joinArgs() + ")";
      }
      return stubExpr("call of computed callee");
    }
    if (type == "SequenceExpression") {
      std::string out = "(";
      for (size_t i = 0; i < node->expressions.size(); ++i) {
        if (i) out += ", ";
        out += expr(node->expressions[i]);
      }
      out += ")";
      return out;
    }
    return stubExpr("C++ expression " + type);
  }

  void emitBody(const AstPtr& block) {
    if (!block || block->body.empty()) return;
    indentLevel_ += 1;
    for (const auto& s : block->body) stmt(s);
    indentLevel_ -= 1;
  }

  // JS wraps a non-block branch in a synthetic one-statement block.
  AstPtr asBlock(const AstPtr& node) {
    if (node->type == "BlockStatement") return node;
    auto b = mk("BlockStatement");
    b->body.push_back(node);
    return b;
  }

  void stmt(const AstPtr& node) {
    if (!node) return;
    const std::string& type = node->type;
    if (type == "EmptyStatement") {
      return;
    }
    if (type == "BlockStatement") {
      emitLine("{");
      emitBody(node);
      emitLine("}");
      return;
    }
    if (type == "VariableDeclaration") {
      for (const auto& d : node->declarations) {
        std::string prefix = declared_.count(d->name) ? "" : "let ";
        declared_.insert(d->name);
        std::string initText;
        if (d->init) {
          initText = " = " + expr(d->init);
        } else if (node->cppType.rfind("std::vector<", 0) == 0) {
          // Default-constructed vector: an empty container, not an
          // undefined binding (mirrors the JS emitter).
          initText = " = []";
        } else if (node->cppType == "std::string") {
          initText = " = \"\"";
        }
        emitLine(prefix + d->name + initText + ";");
      }
      return;
    }
    if (type == "FunctionDeclaration") {
      std::string params;
      for (size_t i = 0; i < node->params.size(); ++i) {
        if (i) params += ", ";
        params += node->params[i].name +
                  (node->params[i].def ? " = " + expr(node->params[i].def) : "");
      }
      emitLine("function " + node->name + "(" + params + ") {");
      emitBody(node->bodyNode);
      emitLine("}");
      return;
    }
    if (type == "ReturnStatement") {
      emitLine(node->argument ? "return " + expr(node->argument) + ";" : "return;");
      return;
    }
    if (type == "ExpressionStatement") {
      auto parts = flattenCout(node->expr);
      if (parts) {
        std::string args;
        for (size_t i = 0; i < parts->size(); ++i) {
          if (i) args += " + ";
          args += expr((*parts)[i]);
        }
        emitLine("console.log(" + args + ");");
        return;
      }
      emitLine(expr(node->expr) + ";");
      return;
    }
    if (type == "IfStatement") {
      emitLine("if (" + expr(node->test) + ") {");
      emitBody(asBlock(node->consequent));
      emitLine("}");
      AstPtr alt = node->alternate;
      while (alt) {
        if (alt->type == "IfStatement") {
          lines_.back() = indentStr() + "} else if (" + expr(alt->test) + ") {";
          emitBody(asBlock(alt->consequent));
          emitLine("}");
          alt = alt->alternate;
        } else {
          lines_.back() = indentStr() + "} else {";
          emitBody(asBlock(alt));
          emitLine("}");
          alt = nullptr;
        }
      }
      return;
    }
    if (type == "ForStatement") {
      std::string init;
      if (node->init) {
        if (node->init->type == "VariableDeclaration") {
          const auto& d = node->init->declarations[0];
          init = "let " + d->name + (d->init ? " = " + expr(d->init) : "");
          declared_.insert(d->name);
        } else {
          init = expr(node->init);
        }
      }
      emitLine("for (" + init + "; " + (node->test ? expr(node->test) : "") +
               "; " + (node->update ? expr(node->update) : "") + ") {");
      emitBody(asBlock(node->bodyNode));
      emitLine("}");
      return;
    }
    if (type == "ForOfStatement") {
      std::string name = node->left->declarations[0]->name;
      std::string prefix = declared_.count(name) ? "" : "let ";
      if (!prefix.empty()) declared_.insert(name);
      noteOnce("forscope",
               "C++ range-for variables are loop-scoped; the translation "
               "declares them before the loop to match C++ scope (JS for-of "
               "would scope them to the loop).");
      emitLine(prefix + name + ";");
      emitLine("for (" + name + " of " + expr(node->right) + ") {");
      emitBody(asBlock(node->bodyNode));
      emitLine("}");
      return;
    }
    if (type == "WhileStatement") {
      emitLine("while (" + expr(node->test) + ") {");
      emitBody(asBlock(node->bodyNode));
      emitLine("}");
      return;
    }
    if (type == "DoWhileStatement") {
      emitLine("do {");
      emitBody(asBlock(node->bodyNode));
      emitLine("} while (" + expr(node->test) + ");");
      return;
    }
    if (type == "SwitchStatement") {
      emitLine("switch (" + expr(node->discriminant) + ") {");
      indentLevel_ += 1;
      for (const auto& c : node->cases) {
        emitLine(c->test ? "case " + expr(c->test) + ":" : "default:");
        indentLevel_ += 1;
        for (const auto& s : c->body) stmt(s);
        indentLevel_ -= 1;
      }
      indentLevel_ -= 1;
      emitLine("}");
      return;
    }
    if (type == "TryStatement") {
      emitLine("try {");
      emitBody(node->bodyNode);
      emitLine("}");
      if (node->handler) {
        lines_.back() = indentStr() + "} catch (" +
                        (node->handler->hasParam ? node->handler->paramName : "e") +
                        ") {";
        emitBody(node->handler->bodyNode);
        emitLine("}");
      }
      return;
    }
    if (type == "ThrowStatement") {
      emitLine("throw new Error(" + expr(node->argument) + ");");
      return;
    }
    if (type == "BreakStatement") {
      emitLine("break;");
      return;
    }
    if (type == "ContinueStatement") {
      emitLine("continue;");
      return;
    }
    unsupportedStmt("C++ statement " + type + " is not in the v1 scope");
  }
};

}  // namespace detail

// ------------------------------------------------------------------
// Driver (JS translateFromCpp). The parser is constructed inside
// the try, so tokenizer errors take the same graceful fallback as
// parser errors, exactly as in JS.
// ------------------------------------------------------------------

inline Result translate_cpp_to_js(const std::string& code) {
  Report report;
  report.ok = true;
  report.from = "cpp";
  report.to = "javascript";
  report.staticOnly = true;
  report.notes.push_back(
      "Static-only leg: there is no tracer for C++, so this translation uses "
      "the source alone — no runtime types, no branch evidence.");
  detail::AstPtr ast;
  try {
    detail::CppParser parser(code);  // tokenizes in the constructor
    ast = parser.parseProgram();
  } catch (const CppParseError& e) {
    detail::markUnsupported(report, "C++ subset parser",
                            "could not parse the C++ source: " +
                                std::string(e.what()));
    std::string msg = e.what();
    for (char& c : msg) {
      if (c == '"') c = '\'';
    }
    Result r;
    r.code = "throw new Error(\"IrohRedux: could not parse the C++ source: " +
             msg + "\");\n";
    r.report = report;
    return r;
  }
  if (!ast->includes.empty()) {
    std::string note =
        "Preprocessor lines are skipped (they have no JS equivalent): ";
    for (size_t i = 0; i < ast->includes.size(); ++i) {
      if (i) note += ", ";
      note += ast->includes[i];
    }
    report.notes.push_back(note);
  }
  detail::CppJSEmitter emitter(report);
  std::string out = emitter.run(ast);
  long fnCount = 0;
  for (const auto& item : ast->body) {
    if (item->type == "FunctionDeclaration") fnCount += 1;
  }
  if (fnCount > 0) {
    report.clean.push_back(
        {"functions", fnCount, "function definitions translated"});
  }
  Result r;
  r.code = out;
  r.report = report;
  return r;
}

}  // namespace translate
}  // namespace iroh
