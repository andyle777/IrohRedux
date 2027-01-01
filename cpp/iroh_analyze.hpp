// IrohRedux — C++ port of the AI analysis layer (src/analyze.js),
// slices 1–2 (port runs 6–7): the analyze() entry point complete —
// all six finding types, the unclosed-frames note, and the full
// toolkit scorecard (coverage / fidelity / overhead) — together
// with the neuron it depends on (src/neurons.js: extractFeatures,
// createPerceptron's predict path with the trained default weights,
// classifyWindow) and the category tables from src/labels.js
// (CATEGORY order, REACHABLE_CATEGORIES). Slice 2 adds the
// tracer-driver wrappers (analyzeTrace / analyzeTraceAsync /
// analyzeModule) and the perceptron's train(), completing the
// module: nothing in src/analyze.js or src/neurons.js is left
// unported.
//
// Strategy, per the run-4 precedent: where the JS implementation
// relies on a host parser, the port obtains the parse the same way.
// inspectSource() needs an acorn AST of options.source, so a small
// node helper (embedded below) parses with the repo's own
// node_modules/acorn under the exact options src/utils.js parse()
// uses ({ecmaVersion: "latest", allowHashBang: true} — no module
// retry: utils.parse has none, and the JS oracle confirms a module
// source yields null statements). The helper emits the AST as JSON
// (dropping the loc/range/start/end keys the JS walk skips anyway,
// and marking BigInt literal values, which JSON cannot carry); the
// statement/blind-spot walk itself is native C++ below. Everything
// else — findings, scorecard, features, perceptron — is native.
//
// Numbers are IEEE doubles throughout, computed in the JS order, and
// the serializer renders them with ECMAScript Number::toString
// (shortest round-trip), so the analysis document matches the JS
// oracle byte for byte on the battery cases. Math.round is mirrored
// as floor(x + 0.5), which is its exact semantics (including the
// -0 outcome, which stringifies as "0" either way).
//
// JS object key order is load-bearing in two places and mirrored:
// groupByHash keys are String(hash) — canonical integer keys iterate
// in ascending numeric order before all other keys, exactly as
// Object.keys orders them — and every output object is built in the
// JS literal's key order.

#ifndef IROH_ANALYZE_HPP
#define IROH_ANALYZE_HPP

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <unistd.h>

#include "iroh.hpp"

namespace iroh {

// ------------------------------------------------------------------
// Small Json builders (iroh.hpp's Json is parse-oriented).
// ------------------------------------------------------------------

inline Json mkJsonNull() { return Json{}; }

inline Json mkJsonBool(bool b) {
  Json v;
  v.value = b;
  return v;
}

inline Json mkJsonNum(double d) {
  Json v;
  v.value = d;
  return v;
}

inline Json mkJsonStr(const std::string& s) {
  Json v;
  v.value = s;
  return v;
}

inline Json mkJsonArr(Json::Array a) {
  Json v;
  v.value = std::move(a);
  return v;
}

inline Json mkJsonObj(Json::Object o) {
  Json v;
  v.value = std::move(o);
  return v;
}

inline void objSet(Json& obj, const std::string& key, Json val) {
  // Assign in place when the key exists (order preserved), else append.
  Json::Object& o = std::get<Json::Object>(obj.value);
  for (auto& kv : o) {
    if (kv.first == key) {
      kv.second = std::move(val);
      return;
    }
  }
  o.emplace_back(key, std::move(val));
}

// ------------------------------------------------------------------
// ECMAScript formatting: Number::toString (shortest round-trip, the
// same algorithm as detail::jsNumberToString in iroh_translate.hpp)
// and a JSON.stringify for analysis documents (short escapes for the
// named control characters, \u00XX below 0x20, other bytes passed
// through — the pass-through matches the house precedent; strings in
// an analysis are identifiers, messages and notes).
// ------------------------------------------------------------------

inline std::string analyzeNumToString(double v) {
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

inline std::string analyzeJsonStringify(const Json& v) {
  if (v.is_null()) return "null";
  if (v.is_bool()) return v.as_bool() ? "true" : "false";
  if (v.is_number()) {
    double d = v.as_number();
    // JSON.stringify renders non-finite numbers as null.
    if (std::isnan(d) || std::isinf(d)) return "null";
    return analyzeNumToString(d);
  }
  if (v.is_string()) {
    const std::string& s = v.as_string();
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
            char tmp[8];
            std::snprintf(tmp, sizeof(tmp), "\\u%04x", c);
            out += tmp;
          } else {
            out += static_cast<char>(c);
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
      out += analyzeJsonStringify(e);
    }
    out += "]";
    return out;
  }
  std::string out = "{";
  bool first = true;
  for (const auto& kv : v.as_object()) {
    if (!first) out += ",";
    first = false;
    out += analyzeJsonStringify(mkJsonStr(kv.first));
    out += ":";
    out += analyzeJsonStringify(kv.second);
  }
  out += "}";
  return out;
}

// Math.round: round half toward +infinity.
inline double jsRound(double x) { return std::floor(x + 0.5); }

// JS truthiness for the value kinds an event field can hold.
inline bool jsTruthy(const Json& v) {
  if (v.is_null()) return false;
  if (v.is_bool()) return v.as_bool();
  if (v.is_number()) {
    double d = v.as_number();
    return d != 0 && !std::isnan(d);
  }
  if (v.is_string()) return !v.as_string().empty();
  return true;  // arrays and objects are truthy
}

// JS String(value) for the scalar kinds, as used by groupByHash keys,
// the feature-extraction seen key, and message concatenation.
inline std::string jsStringOf(const Json& v) {
  if (v.is_null()) return "null";
  if (v.is_bool()) return v.as_bool() ? "true" : "false";
  if (v.is_number()) return analyzeNumToString(v.as_number());
  if (v.is_string()) return v.as_string();
  if (v.is_array()) {
    std::string out;
    bool first = true;
    for (const Json& e : v.as_array()) {
      if (!first) out += ",";
      first = false;
      if (!e.is_null()) out += jsStringOf(e);
    }
    return out;
  }
  return "[object Object]";
}

// String(value) where an absent field reads as "undefined".
inline std::string jsStringOfField(const Json& parent, const std::string& key) {
  if (!parent.is_object() || !parent.has(key)) return "undefined";
  return jsStringOf(parent[key]);
}

// ------------------------------------------------------------------
// src/labels.js — the CATEGORY table (insertion order is the model
// order) and the per-tracer reachable sets (1.1.1, F4).
// ------------------------------------------------------------------

inline const std::vector<std::string>& analyzeCategoryNames() {
  static const std::vector<std::string> kNames = {
      "THIS",   "UNARY",  "UPDATE", "BINARY",   "LOGICAL",  "TERNARY",
      "ASSIGN", "ALLOC",  "MEMBER", "LITERAL",  "IDENTIFIER", "TRY",
      "CATCH",  "FINALLY", "OP_NEW", "VAR",     "IF",       "ELSE",
      "SWITCH", "CASE",   "BREAK",  "CONTINUE", "LOOP",     "CALL",
      "FUNCTION", "BLOCK", "PROGRAM", "METHOD", "SUPER",    "AWAIT",
  };
  return kNames;
}

inline std::vector<std::string> analyzeReachableCategories(
    const std::string& language) {
  if (language == "python") {
    return {"ASSIGN", "CATCH", "CALL", "FUNCTION", "IF", "LOOP"};
  }
  if (language == "cpp") {
    return {"CALL", "FUNCTION"};
  }
  if (language == "irohscript" || language == "basic") {
    return {"ASSIGN", "CALL", "FUNCTION", "IF", "LOOP"};
  }
  // javascript, null and every unknown language: all categories.
  return analyzeCategoryNames();
}

// ------------------------------------------------------------------
// src/neurons.js — feature extraction and the default perceptron's
// predict path. The trained model (personality-matrix.json) is the
// source of truth for the constants: weights
// [0.1218, 0.1037, 0.1217, -0.0253, 0.0328], bias -0.1.
// PredictScore(f, w) = w.bias + w.w0*calls + w.w1*depth + w.w2*repeat
//   + w.w3*imbalance + w.w4*mix   (neurons-irohscript.js), evaluated
// in that order; the label is read off the score rounded to four
// decimals (Math.round(score * 10000) / 10000), "hot" when >= 0.
// ------------------------------------------------------------------

struct NeuronFeatures {
  double calls = 0;
  double depth = 0;
  double repeat = 0;
  double imbalance = 0;
  double mix = 0;
};

struct NeuronClassification {
  std::string label;
  double score = 0;
  NeuronFeatures features;
};

namespace detail {

inline bool evIs(const Json& e, const char* field, const char* want) {
  if (!e.is_object()) return false;
  const Json& v = e[field];
  return v.is_string() && v.as_string() == want;
}

inline bool evValueIsBool(const Json& e, bool want) {
  if (!e.is_object()) return false;
  const Json& v = e["value"];
  return v.is_bool() && v.as_bool() == want;
}

}  // namespace detail

inline NeuronFeatures extractFeatures(const Json& events) {
  NeuronFeatures features;
  if (!events.is_array() || events.as_array().empty()) return features;
  const Json::Array& evs = events.as_array();
  double total = static_cast<double>(evs.size());
  long callCount = 0;
  double maxDepth = 0;
  long busyCount = 0;
  long trueCount = 0;
  long falseCount = 0;
  std::unordered_set<std::string> seen;
  double distinct = 0;
  for (const Json& e : evs) {
    std::string key = jsStringOfField(e, "event") + ":" + jsStringOfField(e, "hash");
    if (seen.insert(key).second) distinct += 1;
    if (detail::evIs(e, "event", "FUNCTION_CALL") &&
        detail::evIs(e, "trigger", "before")) {
      callCount += 1;
    }
    if (detail::evIs(e, "event", "FUNCTION_ENTER") && e.is_object()) {
      const Json& ind = e["indent"];
      if (ind.is_number() && ind.as_number() > maxDepth) {
        maxDepth = ind.as_number();
      }
    }
    if (e.is_object()) {
      const Json& cat = e["category"];
      if (cat.is_string() && (cat.as_string() == "CALL" || cat.as_string() == "LOOP")) {
        busyCount += 1;
      }
    }
    if (detail::evIs(e, "event", "IF_TEST")) {
      if (detail::evValueIsBool(e, true)) trueCount += 1;
      else if (detail::evValueIsBool(e, false)) falseCount += 1;
    }
  }
  features.calls = std::min(callCount / 50.0, 1.0);
  features.depth = std::min(maxDepth / 20.0, 1.0);
  features.repeat = total > 0 ? 1 - distinct / total : 0;
  double branchTotal = static_cast<double>(trueCount + falseCount);
  features.imbalance = branchTotal > 0
      ? std::fabs(static_cast<double>(trueCount - falseCount)) / branchTotal
      : 0;
  features.mix = busyCount / total;
  return features;
}

inline NeuronClassification classifyWindow(const Json& events) {
  static const double kWeights[5] = {0.1218, 0.1037, 0.1217, -0.0253, 0.0328};
  static const double kBias = -0.1;
  NeuronClassification out;
  out.features = extractFeatures(events);
  const NeuronFeatures& f = out.features;
  double x[5] = {f.calls, f.depth, f.repeat, f.imbalance, f.mix};
  for (int i = 0; i < 5; ++i) {
    if (x[i] == 0 || std::isnan(x[i])) x[i] = 0;  // featuresToArray's || 0
  }
  double raw = kBias + kWeights[0] * x[0] + kWeights[1] * x[1] +
               kWeights[2] * x[2] + kWeights[3] * x[3] + kWeights[4] * x[4];
  out.score = jsRound(raw * 10000) / 10000;
  out.label = out.score >= 0 ? "hot" : "normal";
  return out;
}

// ------------------------------------------------------------------
// src/neurons.js — the full perceptron (createPerceptron), slice 2
// (port run 7): predict for arbitrary weights/bias (classifyWindow
// above is the default model's predict path, the one analyze()
// uses) and train().
//
// Predict: the scoring core is the IrohScript perceptron as compiled
// into src/neurons-irohscript.js — score = bias + w0*calls +
// w1*depth + w2*repeat + w3*imbalance + w4*mix, evaluated in that
// order — and the label is read off the score rounded to four
// decimals (Math.round(score * 10000) / 10000), "hot" when the
// rounded score is >= 0. So a raw -0.00001 rounds to -0 and still
// reads "hot", exactly as in JS (the case src/neurons.js's own
// comment calls out). Every feature read passes through the JS
// `|| 0` rule (0, -0 and NaN all become +0): once when predict
// builds its feature struct / featuresToArray converts the object
// form, and again in train's update — mirrored at each site.
//
// train(samples, epochs = 100, learningRate = 0.1) runs the classic
// perceptron update over the samples in order — deterministic, no
// shuffling, no randomness — stops early when an epoch makes no
// errors, and returns the number of updates made. Updates apply
// immediately: a sample later in an epoch is predicted with the
// weights as changed by the samples before it, as in JS.
// ------------------------------------------------------------------

namespace detail {

// The JS `v || 0` for a number: 0, -0 and NaN become +0.
inline double jsOrZero(double v) {
  return (v == 0 || std::isnan(v)) ? 0 : v;
}

}  // namespace detail

struct PerceptronPrediction {
  double score = 0;
  std::string label;
};

struct PerceptronTrainSample {
  double x[5] = {0, 0, 0, 0, 0};
  int y = 0;
};

// A train sample in the object form: featuresToArray
// (src/neurons.js) reads the five fields, each through `|| 0`, in
// FEATURE_NAMES order.
inline PerceptronTrainSample trainSampleFromFeatures(const NeuronFeatures& f,
                                                     int y) {
  PerceptronTrainSample s;
  s.x[0] = detail::jsOrZero(f.calls);
  s.x[1] = detail::jsOrZero(f.depth);
  s.x[2] = detail::jsOrZero(f.repeat);
  s.x[3] = detail::jsOrZero(f.imbalance);
  s.x[4] = detail::jsOrZero(f.mix);
  s.y = y;
  return s;
}

struct Perceptron {
  double weights[5] = {0, 0, 0, 0, 0};
  double bias = 0;

  // createPerceptron() with no arguments: the trained default model
  // (personality-matrix.json, via src/neurons.js's DEFAULT_WEIGHTS /
  // DEFAULT_BIAS — the same constants classifyWindow uses).
  static Perceptron defaultModel() {
    Perceptron p;
    const double w[5] = {0.1218, 0.1037, 0.1217, -0.0253, 0.0328};
    for (int i = 0; i < 5; ++i) p.weights[i] = w[i];
    p.bias = -0.1;
    return p;
  }

  // createPerceptron(weights, bias): the weights are copied (JS
  // slices the array) and the bias taken as given.
  static Perceptron fromWeights(const double w[5], double b) {
    Perceptron p;
    for (int i = 0; i < 5; ++i) p.weights[i] = w[i];
    p.bias = b;
    return p;
  }

  // predict(features) with the features as an array.
  PerceptronPrediction predictArray(const double xIn[5]) const {
    double x[5];
    for (int i = 0; i < 5; ++i) x[i] = detail::jsOrZero(xIn[i]);
    double raw = bias + weights[0] * x[0] + weights[1] * x[1] +
                 weights[2] * x[2] + weights[3] * x[3] + weights[4] * x[4];
    PerceptronPrediction out;
    out.score = jsRound(raw * 10000) / 10000;
    out.label = out.score >= 0 ? "hot" : "normal";
    return out;
  }

  // predict(features) with the features in the object form.
  PerceptronPrediction predictFeatures(const NeuronFeatures& f) const {
    double x[5] = {f.calls, f.depth, f.repeat, f.imbalance, f.mix};
    return predictArray(x);
  }

  // train(samples, epochs, learningRate) — see the section comment.
  int train(const std::vector<PerceptronTrainSample>& samples,
            int epochs = 100, double learningRate = 0.1) {
    int updates = 0;
    for (int ee = 0; ee < epochs; ++ee) {
      int errors = 0;
      for (const PerceptronTrainSample& s : samples) {
        PerceptronPrediction result = predictArray(s.x);
        int pred = result.label == "hot" ? 1 : 0;
        if (pred != s.y) {
          errors += 1;
          updates += 1;
          double d = static_cast<double>(s.y - pred);
          for (int jj = 0; jj < 5; ++jj) {
            weights[jj] += learningRate * d * detail::jsOrZero(s.x[jj]);
          }
          bias += learningRate * d;
        }
      }
      if (errors == 0) break;
    }
    return updates;
  }
};

// ------------------------------------------------------------------
// inspectSource — the acorn parse comes from a node helper (see the
// header comment); the walk is native. Returns false when the source
// does not parse (the JS inspectSource returns null), which the
// caller renders as null statements / null blind-spot count.
// ------------------------------------------------------------------

struct AnalyzePortOptions {
  // Repo root for node_modules/acorn: explicit option, then
  // $IROH_REPO_ROOT, then the current directory (as in run 4).
  std::string repoRoot;
};

namespace detail {

inline const char* analyzeParseHelper() {
  return R"HELPER("use strict";
var fs = require("fs");
var root = process.argv[2];
var file = process.argv[3];
var acorn = require(root + "/node_modules/acorn");
var code = fs.readFileSync(file, "utf8");
function replacer(key, value) {
  if (typeof value === "bigint") return { "__iroh_bigint": value.toString() };
  if (key === "loc" || key === "range" || key === "start" || key === "end") return undefined;
  return value;
}
var out = { ast: null, parseError: null };
try {
  out.ast = acorn.parse(code, { ecmaVersion: "latest", allowHashBang: true });
} catch (e) {
  try {
    out.ast = acorn.parse(code, { ecmaVersion: "latest", allowHashBang: true, sourceType: "module" });
  } catch (e2) {
    out.parseError = (e2 && e2.message) || String(e2);
  }
}
process.stdout.write(JSON.stringify(out, replacer) + "\n");
)HELPER";
}

inline std::string analyzeResolveRoot(const AnalyzePortOptions& options) {
  if (!options.repoRoot.empty()) return options.repoRoot;
  const char* env = std::getenv("IROH_REPO_ROOT");
  if (env && *env) return env;
  return ".";
}

inline std::string shellQuote(const std::string& s) {
  std::string out = "'";
  for (char c : s) {
    if (c == '\'') out += "'\\''";
    else out += c;
  }
  out += "'";
  return out;
}

inline bool writeTextFile(const std::string& path, const std::string& text) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  std::fwrite(text.data(), 1, text.size(), f);
  std::fclose(f);
  return true;
}

// Runs the acorn helper; on success fills `ast` and returns true.
// Any failure — node missing, helper error, parse error — returns
// false: the JS function's null covers "could not parse", and the
// subprocess is this port's only parse path.
inline bool runAnalyzeParseHelper(const std::string& code,
                                  const AnalyzePortOptions& options,
                                  Json& ast) {
  std::string root = analyzeResolveRoot(options);
  const char* tmp = std::getenv("TMPDIR");
  std::string dir = tmp ? tmp : "/tmp";
  std::string base = dir + "/iroh_analyze_" +
                     std::to_string(static_cast<long long>(::getpid()));
  std::string helperFile = base + ".js";
  std::string srcFile = base + ".src.js";
  if (!writeTextFile(helperFile, analyzeParseHelper()) ||
      !writeTextFile(srcFile, code)) {
    return false;
  }
  std::string cmd = "node " + shellQuote(helperFile) + " " + shellQuote(root) +
                    " " + shellQuote(srcFile) + " 2>/dev/null";
  std::string out;
  std::FILE* pipe = ::popen(cmd.c_str(), "r");
  if (pipe) {
    char buf[8192];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), pipe)) > 0) out.append(buf, n);
    ::pclose(pipe);
  }
  std::remove(helperFile.c_str());
  std::remove(srcFile.c_str());
  if (out.empty()) return false;
  Json doc;
  try {
    doc = JsonParser(out).parse();
  } catch (...) {
    return false;
  }
  if (!doc.is_object()) return false;
  const Json& perr = doc["parseError"];
  if (perr.is_string()) return false;
  const Json& a = doc["ast"];
  if (!a.is_object()) return false;
  ast = a;
  return true;
}

struct SourceCounts {
  long statements = 0;
  long blindSpots = 0;
};

inline void inspectWalk(const Json& node, SourceCounts& counts) {
  if (node.is_array()) {
    for (const Json& e : node.as_array()) inspectWalk(e, counts);
    return;
  }
  if (!node.is_object()) return;
  const Json& type = node["type"];
  if (type.is_string()) {
    const std::string& t = type.as_string();
    const std::string kSuffix = "Statement";
    if ((t.size() >= kSuffix.size() &&
         t.compare(t.size() - kSuffix.size(), kSuffix.size(), kSuffix) == 0) ||
        t == "VariableDeclaration" || t == "FunctionDeclaration") {
      counts.statements += 1;
    }
    if (t == "AssignmentExpression") {
      const Json& left = node["left"];
      if (left.is_object()) {
        const Json& lt = left["type"];
        if (lt.is_string() && lt.as_string() == "MemberExpression") {
          const Json& prop = left["property"];
          const Json& pt = prop.is_object() ? prop["type"] : Json{};
          if (pt.is_string() && pt.as_string() == "PrivateIdentifier") {
            counts.blindSpots += 1;
          }
        } else if (lt.is_string() &&
                   (lt.as_string() == "ArrayPattern" ||
                    lt.as_string() == "ObjectPattern")) {
          counts.blindSpots += 1;
        }
      }
    }
  }
  for (const auto& kv : node.as_object()) {
    if (kv.first == "loc" || kv.first == "range" || kv.first == "start" ||
        kv.first == "end") {
      continue;
    }
    inspectWalk(kv.second, counts);
  }
}

}  // namespace detail

inline bool inspectSource(const std::string& code,
                          const AnalyzePortOptions& options,
                          detail::SourceCounts& counts) {
  Json ast;
  if (!detail::runAnalyzeParseHelper(code, options, ast)) return false;
  counts = detail::SourceCounts{};
  detail::inspectWalk(ast, counts);
  return true;
}

// ------------------------------------------------------------------
// src/analyze.js — analyze(events, options).
// ------------------------------------------------------------------

namespace detail {

struct HashGroup {
  Json hash;        // the first event's hash value (null when absent)
  bool hasHash = false;
  Json kind;        // the first event's kind (null when absent)
  Json name;        // the first event's name (null when absent)
  std::vector<const Json*> events;
};

// groupByHash: groups in JS Object.keys order — canonical integer
// keys ascending first, then the rest in insertion order.
struct GroupMap {
  std::unordered_map<std::string, size_t> byKey;
  std::vector<std::pair<std::string, HashGroup>> insertion;

  HashGroup* find(const std::string& key) {
    auto it = byKey.find(key);
    if (it == byKey.end()) return nullptr;
    return &insertion[it->second].second;
  }
  HashGroup& add(const std::string& key) {
    byKey[key] = insertion.size();
    insertion.emplace_back(key, HashGroup{});
    return insertion.back().second;
  }
  std::vector<const HashGroup*> ordered() const {
    std::vector<const std::pair<std::string, HashGroup>*> idx;
    std::vector<const std::pair<std::string, HashGroup>*> rest;
    for (const auto& kv : insertion) {
      (isCanonicalIndexKey(kv.first) ? idx : rest).push_back(&kv);
    }
    std::sort(idx.begin(), idx.end(),
              [](const std::pair<std::string, HashGroup>* a,
                 const std::pair<std::string, HashGroup>* b) {
                return std::stoll(a->first) < std::stoll(b->first);
              });
    std::vector<const HashGroup*> out;
    for (auto* p : idx) out.push_back(&p->second);
    for (auto* p : rest) out.push_back(&p->second);
    return out;
  }
  static bool isCanonicalIndexKey(const std::string& s) {
    if (s.empty() || s.size() > 10) return false;
    if (s.size() > 1 && s[0] == '0') return false;
    for (char c : s) {
      if (c < '0' || c > '9') return false;
    }
    // Array indices run to 2^32 - 2; 2^32 - 1 itself is not one.
    return std::stoll(s) < 4294967295LL;
  }
};

inline GroupMap groupByHash(const Json::Array& events, const char* eventName,
                            const char* trigger) {
  GroupMap groups;
  for (const Json& e : events) {
    if (!evIs(e, "event", eventName)) continue;
    if (trigger && !evIs(e, "trigger", trigger)) continue;
    std::string key = jsStringOfField(e, "hash");
    HashGroup* g = groups.find(key);
    if (!g) {
      g = &groups.add(key);
      if (e.is_object() && e.has("hash")) {
        g->hash = e["hash"];
        g->hasHash = true;
      }
      if (e.is_object()) {
        if (e.has("kind")) g->kind = e["kind"];
        if (e.has("name")) g->name = e["name"];
      }
    }
    g->events.push_back(&e);
  }
  return groups;
}

inline Json neuronLabelJson(const NeuronClassification& neuron) {
  Json::Object o;
  o.emplace_back("label", mkJsonStr(neuron.label));
  o.emplace_back("score", mkJsonNum(neuron.score));
  return mkJsonObj(std::move(o));
}

}  // namespace detail

inline Json analyze(const Json& eventsIn, const Json& optionsIn,
                    const AnalyzePortOptions& portOptions) {
  Json options = optionsIn.is_object() ? optionsIn : mkJsonObj(Json::Object{});
  auto threshold = [&](const char* key, double dflt) {
    const Json& v = options[key];
    if (!options.has(key)) return dflt;
    if (v.is_number()) return v.as_number();
    if (v.is_null()) return 0.0;
    return std::numeric_limits<double>::quiet_NaN();
  };
  const double hotLoopThreshold = threshold("hotLoopThreshold", 100);
  const double deepRecursionThreshold = threshold("deepRecursionThreshold", 20);
  const double repeatMin = threshold("repeatSequenceMinOccurrences", 3);
  const double oneSidedMin = threshold("oneSidedMinTests", 5);

  static const Json::Array kEmptyEvents;
  const Json::Array& events = eventsIn.is_array() ? eventsIn.as_array() : kEmptyEvents;
  const double totalEvents = static_cast<double>(events.size());

  // --- Window classification (the neuron) -------------------------
  NeuronClassification neuron = classifyWindow(eventsIn.is_array() ? eventsIn : mkJsonArr(Json::Array{}));

  // --- Per-hash groups ---------------------------------------------
  detail::GroupMap loopEnters = detail::groupByHash(events, "LOOP_ENTER", "enter");
  detail::GroupMap loopTests = detail::groupByHash(events, "LOOP_TEST", "test");
  detail::GroupMap ifTests = detail::groupByHash(events, "IF_TEST", "test");
  detail::GroupMap catches = detail::groupByHash(events, "CATCH_ENTER", "enter");

  // --- Findings ------------------------------------------------------
  Json::Array findings;
  const std::string neuronNote =
      "The perceptron classifies hot vs normal only; this finding is not a "
      "hotness phenomenon, so it carries no neuron label.";
  auto kindOrNull = [](const detail::HashGroup& g) {
    return jsTruthy(g.kind) ? g.kind : mkJsonNull();
  };

  // HOT_LOOP
  for (const detail::HashGroup* g : loopTests.ordered()) {
    long iterations = 0;
    for (const Json* e : g->events) {
      if (detail::evValueIsBool(*e, true)) iterations += 1;
    }
    if (iterations >= hotLoopThreshold) {
      Json::Object ev;
      ev.emplace_back("hash", g->hasHash ? g->hash : mkJsonNull());
      ev.emplace_back("kind", kindOrNull(*g));
      ev.emplace_back("iterations", mkJsonNum(iterations));
      ev.emplace_back("tests", mkJsonNum(static_cast<double>(g->events.size())));
      ev.emplace_back("threshold", mkJsonNum(hotLoopThreshold));
      Json::Object f;
      f.emplace_back("code", mkJsonStr("HOT_LOOP"));
      f.emplace_back("severity", mkJsonStr("warning"));
      f.emplace_back("message", mkJsonStr("Loop entered " + std::to_string(iterations) +
                                          " times (threshold " +
                                          analyzeNumToString(hotLoopThreshold) + ")."));
      f.emplace_back("evidence", mkJsonObj(std::move(ev)));
      f.emplace_back("neuron", detail::neuronLabelJson(neuron));
      findings.push_back(mkJsonObj(std::move(f)));
    }
  }

  // ZERO_ITERATION_LOOP
  for (const detail::HashGroup* g : loopTests.ordered()) {
    std::string key = g->hasHash ? jsStringOf(g->hash) : "undefined";
    if (!loopEnters.find(key) && !g->events.empty()) {
      Json::Object ev;
      ev.emplace_back("hash", g->hasHash ? g->hash : mkJsonNull());
      ev.emplace_back("kind", kindOrNull(*g));
      ev.emplace_back("tests", mkJsonNum(static_cast<double>(g->events.size())));
      ev.emplace_back("iterations", mkJsonNum(0));
      Json::Object f;
      f.emplace_back("code", mkJsonStr("ZERO_ITERATION_LOOP"));
      f.emplace_back("severity", mkJsonStr("info"));
      f.emplace_back("message", mkJsonStr("Loop tested " +
                                          std::to_string(g->events.size()) +
                                          " time(s) but its body never ran."));
      f.emplace_back("evidence", mkJsonObj(std::move(ev)));
      f.emplace_back("neuron", mkJsonNull());
      f.emplace_back("neuronNote", mkJsonStr(neuronNote));
      findings.push_back(mkJsonObj(std::move(f)));
    }
  }

  // DEEP_RECURSION
  double maxDepth = 0;
  Json deepestName = mkJsonNull();
  std::unordered_map<std::string, long> callsByName;
  std::vector<std::string> callNameOrder;
  for (const Json& e : events) {
    if (detail::evIs(e, "event", "FUNCTION_ENTER") && e.is_object()) {
      const Json& ind = e["indent"];
      if (ind.is_number() && ind.as_number() > maxDepth) {
        maxDepth = ind.as_number();
        const Json& nm = e["name"];
        deepestName = jsTruthy(nm) ? nm : mkJsonNull();
      }
    }
    if (detail::evIs(e, "event", "FUNCTION_CALL") &&
        detail::evIs(e, "trigger", "before") && e.is_object()) {
      const Json& nm = e["name"];
      if (jsTruthy(nm)) {
        std::string key = jsStringOf(nm);
        if (callsByName.find(key) == callsByName.end()) callNameOrder.push_back(key);
        callsByName[key] += 1;
      }
    }
  }
  long deepestCalls = 0;
  if (deepestName.is_string()) {
    auto it = callsByName.find(deepestName.as_string());
    if (it != callsByName.end()) deepestCalls = it->second;
  }
  if (maxDepth >= deepRecursionThreshold) {
    Json::Object ev;
    ev.emplace_back("name", deepestName);
    ev.emplace_back("maxDepth", mkJsonNum(maxDepth));
    ev.emplace_back("threshold", mkJsonNum(deepRecursionThreshold));
    ev.emplace_back("calls", mkJsonNum(deepestCalls));
    Json::Object f;
    f.emplace_back("code", mkJsonStr("DEEP_RECURSION"));
    f.emplace_back("severity", mkJsonStr("warning"));
    f.emplace_back("message", mkJsonStr("Call depth reached " + analyzeNumToString(maxDepth) +
                                        " (threshold " + analyzeNumToString(deepRecursionThreshold) +
                                        "), deepest in '" + jsStringOf(deepestName) + "'."));
    f.emplace_back("evidence", mkJsonObj(std::move(ev)));
    f.emplace_back("neuron", detail::neuronLabelJson(neuron));
    findings.push_back(mkJsonObj(std::move(f)));
  }

  // REPEATED_SEQUENCE
  std::vector<std::string> callNames;
  for (const Json& e : events) {
    if (detail::evIs(e, "event", "FUNCTION_CALL") &&
        detail::evIs(e, "trigger", "before") && e.is_object()) {
      const Json& nm = e["name"];
      if (jsTruthy(nm)) callNames.push_back(jsStringOf(nm));
    }
  }
  std::vector<std::string> bestSequence;
  bool haveBest = false;
  long bestOccurrences = 0;
  long bestLength = 0;
  for (long n = 2; n <= 4; ++n) {
    std::unordered_map<std::string, long> counts;
    std::vector<std::string> order;
    for (size_t ii = 0; ii + static_cast<size_t>(n) <= callNames.size(); ++ii) {
      std::string seq;
      for (long jj = 0; jj < n; ++jj) {
        if (jj) seq += "\n";
        seq += callNames[ii + jj];
      }
      if (counts.find(seq) == counts.end()) order.push_back(seq);
      counts[seq] += 1;
    }
    for (const std::string& seq : order) {
      long occ = counts[seq];
      if (occ >= repeatMin && (occ > bestOccurrences ||
                               (occ == bestOccurrences && n > bestLength))) {
        bestSequence.clear();
        size_t start = 0;
        while (true) {
          size_t nl = seq.find('\n', start);
          if (nl == std::string::npos) {
            bestSequence.push_back(seq.substr(start));
            break;
          }
          bestSequence.push_back(seq.substr(start, nl - start));
          start = nl + 1;
        }
        bestOccurrences = occ;
        bestLength = n;
        haveBest = true;
      }
    }
  }
  if (haveBest) {
    Json::Array seqArr;
    std::string joined;
    for (size_t i = 0; i < bestSequence.size(); ++i) {
      seqArr.push_back(mkJsonStr(bestSequence[i]));
      if (i) joined += ", ";
      joined += bestSequence[i];
    }
    Json::Object ev;
    ev.emplace_back("sequence", mkJsonArr(std::move(seqArr)));
    ev.emplace_back("occurrences", mkJsonNum(bestOccurrences));
    ev.emplace_back("length", mkJsonNum(bestLength));
    ev.emplace_back("threshold", mkJsonNum(repeatMin));
    Json::Object f;
    f.emplace_back("code", mkJsonStr("REPEATED_SEQUENCE"));
    f.emplace_back("severity", mkJsonStr("info"));
    f.emplace_back("message", mkJsonStr("Call sequence [" + joined + "] repeated " +
                                        std::to_string(bestOccurrences) + " times."));
    f.emplace_back("evidence", mkJsonObj(std::move(ev)));
    f.emplace_back("neuron", detail::neuronLabelJson(neuron));
    findings.push_back(mkJsonObj(std::move(f)));
  }

  // ONE_SIDED_BRANCH
  for (const detail::HashGroup* g : ifTests.ordered()) {
    long trueCount = 0;
    long falseCount = 0;
    for (const Json* e : g->events) {
      if (detail::evValueIsBool(*e, true)) trueCount += 1;
      else if (detail::evValueIsBool(*e, false)) falseCount += 1;
    }
    long total = trueCount + falseCount;
    if (total >= oneSidedMin && (trueCount == 0 || falseCount == 0)) {
      Json::Object ev;
      ev.emplace_back("hash", g->hasHash ? g->hash : mkJsonNull());
      ev.emplace_back("trueCount", mkJsonNum(trueCount));
      ev.emplace_back("falseCount", mkJsonNum(falseCount));
      ev.emplace_back("tests", mkJsonNum(total));
      Json::Object f;
      f.emplace_back("code", mkJsonStr("ONE_SIDED_BRANCH"));
      f.emplace_back("severity", mkJsonStr("info"));
      f.emplace_back("message", mkJsonStr("If evaluated " + std::to_string(total) +
                                          " time(s), always " +
                                          (trueCount > 0 ? "true" : "false") +
                                          " \u2014 the other arm never fired."));
      f.emplace_back("evidence", mkJsonObj(std::move(ev)));
      f.emplace_back("neuron", mkJsonNull());
      f.emplace_back("neuronNote", mkJsonStr(neuronNote));
      findings.push_back(mkJsonObj(std::move(f)));
    }
  }

  // THROWING_PATH
  {
    std::vector<const detail::HashGroup*> ordered = catches.ordered();
    if (!ordered.empty()) {
      long catchCount = 0;
      Json::Array hashes;
      for (const detail::HashGroup* g : ordered) {
        catchCount += static_cast<long>(g->events.size());
        hashes.push_back(g->hasHash ? g->hash : mkJsonNull());
      }
      Json::Object ev;
      ev.emplace_back("catches", mkJsonNum(catchCount));
      ev.emplace_back("hashes", mkJsonArr(std::move(hashes)));
      Json::Object f;
      f.emplace_back("code", mkJsonStr("THROWING_PATH"));
      f.emplace_back("severity", mkJsonStr("warning"));
      f.emplace_back("message", mkJsonStr("Exceptions were caught " +
                                          std::to_string(catchCount) +
                                          " time(s) during the trace."));
      f.emplace_back("evidence", mkJsonObj(std::move(ev)));
      f.emplace_back("neuron", mkJsonNull());
      f.emplace_back("neuronNote", mkJsonStr(neuronNote));
      findings.push_back(mkJsonObj(std::move(f)));
    }
  }

  // Unclosed frames (1.1.1, M3)
  struct OpenFrame {
    Json name;
    bool hasIndent;
    double indent;
  };
  std::vector<OpenFrame> openFrames;
  for (const Json& e : events) {
    if (detail::evIs(e, "event", "FUNCTION_ENTER")) {
      OpenFrame fr;
      const Json& nm = e.is_object() ? e["name"] : Json{};
      fr.name = jsTruthy(nm) ? nm : mkJsonNull();
      const Json& ind = e.is_object() ? e["indent"] : Json{};
      fr.hasIndent = ind.is_number();
      fr.indent = fr.hasIndent ? ind.as_number() : 0;
      openFrames.push_back(std::move(fr));
    } else if (detail::evIs(e, "event", "FUNCTION_LEAVE") ||
               detail::evIs(e, "event", "FUNCTION_RETURN")) {
      const Json& ind = e.is_object() ? e["indent"] : Json{};
      bool eHasIndent = ind.is_number();
      bool popped = false;
      for (long jj = static_cast<long>(openFrames.size()) - 1; jj >= 0; --jj) {
        const OpenFrame& fr = openFrames[static_cast<size_t>(jj)];
        if ((fr.hasIndent && eHasIndent && fr.indent == ind.as_number()) ||
            !fr.hasIndent || !eHasIndent) {
          openFrames.erase(openFrames.begin() + jj);
          popped = true;
          break;
        }
      }
      if (!popped && !openFrames.empty()) openFrames.pop_back();
    }
  }
  Json unclosedFrames = mkJsonNull();
  if (!openFrames.empty()) {
    Json::Array frames;
    for (const OpenFrame& fr : openFrames) frames.push_back(fr.name);
    Json::Object uf;
    uf.emplace_back("count", mkJsonNum(static_cast<double>(openFrames.size())));
    uf.emplace_back("frames", mkJsonArr(std::move(frames)));
    uf.emplace_back("note", mkJsonStr(
        "Frames still open at the end of the trace (e.g. a generator closed "
        "early with .return()/.close()) \u2014 treated as closed. The call "
        "depth is unaffected: the yield already dropped the frame."));
    unclosedFrames = mkJsonObj(std::move(uf));
  }

  // --- Scorecard -----------------------------------------------------
  std::string language = "javascript";
  {
    const Json& lang = options["language"];
    if (jsTruthy(lang)) language = jsStringOf(lang);
  }
  std::vector<std::string> reachableList = analyzeReachableCategories(language);
  std::unordered_set<std::string> reachableSet(reachableList.begin(), reachableList.end());
  (void)reachableSet;
  const double totalCategories = static_cast<double>(analyzeCategoryNames().size());
  std::unordered_set<std::string> firedSet;
  for (const Json& e : events) {
    if (!e.is_object()) continue;
    const Json& cat = e["category"];
    if (jsTruthy(cat)) firedSet.insert(jsStringOf(cat));
  }
  std::vector<std::string> firedCategories(firedSet.begin(), firedSet.end());
  std::sort(firedCategories.begin(), firedCategories.end());
  Json::Array firedArr;
  for (const std::string& c : firedCategories) firedArr.push_back(mkJsonStr(c));
  Json::Array missingArr;
  for (const std::string& c : reachableList) {
    if (!firedSet.count(c)) missingArr.push_back(mkJsonStr(c));
  }
  Json::Object coverage;
  coverage.emplace_back("fired", mkJsonNum(static_cast<double>(firedCategories.size())));
  coverage.emplace_back("reachable", mkJsonNum(static_cast<double>(reachableList.size())));
  coverage.emplace_back("total", mkJsonNum(totalCategories));
  coverage.emplace_back("value", mkJsonNum(
      !reachableList.empty()
          ? jsRound((static_cast<double>(firedCategories.size()) /
                     static_cast<double>(reachableList.size())) * 10000) / 10000
          : 0));
  coverage.emplace_back("firedCategories", mkJsonArr(std::move(firedArr)));
  coverage.emplace_back("missingCategories", mkJsonArr(std::move(missingArr)));
  coverage.emplace_back("note", mkJsonStr(
      std::to_string(firedCategories.size()) + " of " +
      std::to_string(reachableList.size()) + " reachable for a " + language +
      " trace (" + std::to_string(static_cast<long>(totalCategories)) +
      " exist in the model). Assumes an unfiltered trace (events: ALL). A "
      "trace collected with an events filter scores the filter, not the "
      "toolkit."));

  // Fidelity
  std::unordered_set<std::string> hashSet;
  for (const Json& e : events) {
    if (!e.is_object()) continue;
    const Json& h = e["hash"];
    if (h.is_number()) hashSet.insert(analyzeNumToString(h.as_number()));
  }
  const double observedRegions = static_cast<double>(hashSet.size());
  long missingRegions = 0;
  for (const detail::HashGroup* g : loopTests.ordered()) {
    std::string key = g->hasHash ? jsStringOf(g->hash) : "undefined";
    if (!loopEnters.find(key)) missingRegions += 1;
  }
  for (const detail::HashGroup* g : ifTests.ordered()) {
    long t = 0;
    long f = 0;
    for (const Json* e : g->events) {
      if (detail::evValueIsBool(*e, true)) t += 1;
      else if (detail::evValueIsBool(*e, false)) f += 1;
    }
    if (t + f >= oneSidedMin && (t == 0 || f == 0)) missingRegions += 1;
  }
  bool hasSourceInfo = false;
  detail::SourceCounts sourceInfo;
  {
    const Json& src = options["source"];
    if (src.is_string()) {
      hasSourceInfo = inspectSource(src.as_string(), portOptions, sourceInfo);
    }
  }
  Json blindSpotStatements = hasSourceInfo
      ? mkJsonNum(static_cast<double>(sourceInfo.blindSpots)) : mkJsonNull();
  double blindSpotCount = hasSourceInfo ? sourceInfo.blindSpots : 0;
  double totalRegions = observedRegions + missingRegions + blindSpotCount;
  Json::Array knownArr;
  {
    Json::Object b1;
    b1.emplace_back("kind", mkJsonStr("private-field-assignment"));
    b1.emplace_back("note", mkJsonStr(
        "Assignments to private fields (this.#x = ...) are left native and "
        "produce no ASSIGN event (0.4.0)."));
    knownArr.push_back(mkJsonObj(std::move(b1)));
    Json::Object b2;
    b2.emplace_back("kind", mkJsonStr("destructuring-assignment"));
    b2.emplace_back("note", mkJsonStr(
        "Pattern assignments ([a, b] = ... / ({a} = ...)) are left native and "
        "produce no ASSIGN event (0.4.0)."));
    knownArr.push_back(mkJsonObj(std::move(b2)));
  }
  Json::Object fidelity;
  fidelity.emplace_back("observedRegions", mkJsonNum(observedRegions));
  fidelity.emplace_back("missingRegions", mkJsonNum(missingRegions));
  fidelity.emplace_back("blindSpotStatements", blindSpotStatements);
  fidelity.emplace_back("totalRegions", mkJsonNum(totalRegions));
  fidelity.emplace_back("value", mkJsonNum(
      totalRegions > 0 ? jsRound((observedRegions / totalRegions) * 10000) / 10000 : 1));
  fidelity.emplace_back("knownBlindSpots", mkJsonArr(std::move(knownArr)));

  // Overhead
  Json statements = hasSourceInfo
      ? mkJsonNum(static_cast<double>(sourceInfo.statements)) : mkJsonNull();
  double eventsPerRegion = observedRegions > 0
      ? jsRound((totalEvents / observedRegions) * 100) / 100 : 0;
  Json eventsPerStatement = mkJsonNull();
  if (hasSourceInfo && sourceInfo.statements > 0) {
    eventsPerStatement = mkJsonNum(
        jsRound((totalEvents / sourceInfo.statements) * 100) / 100);
  }
  Json::Object overhead;
  overhead.emplace_back("events", mkJsonNum(totalEvents));
  overhead.emplace_back("statements", statements);
  overhead.emplace_back("regions", mkJsonNum(observedRegions));
  overhead.emplace_back("eventsPerStatement", eventsPerStatement);
  overhead.emplace_back("eventsPerRegion", mkJsonNum(eventsPerRegion));
  overhead.emplace_back("value", eventsPerStatement.is_null()
                                     ? mkJsonNum(eventsPerRegion)
                                     : eventsPerStatement);
  overhead.emplace_back("denominator", mkJsonStr(
      eventsPerStatement.is_null() ? "regions" : "statements"));

  Json::Object scores;
  scores.emplace_back("coverage", mkJsonObj(std::move(coverage)));
  scores.emplace_back("fidelity", mkJsonObj(std::move(fidelity)));
  scores.emplace_back("overhead", mkJsonObj(std::move(overhead)));

  long warnings = 0;
  long infos = 0;
  for (const Json& f : findings) {
    const Json& sev = f["severity"];
    if (sev.is_string() && sev.as_string() == "warning") warnings += 1;
    else infos += 1;
  }
  Json::Object summary;
  summary.emplace_back("events", mkJsonNum(totalEvents));
  summary.emplace_back("findings", mkJsonNum(static_cast<double>(findings.size())));
  summary.emplace_back("warnings", mkJsonNum(warnings));
  summary.emplace_back("infos", mkJsonNum(infos));
  summary.emplace_back("maxCallDepth", mkJsonNum(maxDepth));
  summary.emplace_back("distinctRegions", mkJsonNum(observedRegions));
  summary.emplace_back("unclosedFrames", unclosedFrames);

  Json::Object neuronObj;
  neuronObj.emplace_back("label", mkJsonStr(neuron.label));
  neuronObj.emplace_back("score", mkJsonNum(neuron.score));
  Json::Object feats;
  feats.emplace_back("calls", mkJsonNum(neuron.features.calls));
  feats.emplace_back("depth", mkJsonNum(neuron.features.depth));
  feats.emplace_back("repeat", mkJsonNum(neuron.features.repeat));
  feats.emplace_back("imbalance", mkJsonNum(neuron.features.imbalance));
  feats.emplace_back("mix", mkJsonNum(neuron.features.mix));
  neuronObj.emplace_back("features", mkJsonObj(std::move(feats)));

  Json::Object out;
  out.emplace_back("findings", mkJsonArr(std::move(findings)));
  out.emplace_back("scores", mkJsonObj(std::move(scores)));
  out.emplace_back("summary", mkJsonObj(std::move(summary)));
  out.emplace_back("neuron", mkJsonObj(std::move(neuronObj)));
  return mkJsonObj(std::move(out));
}

// ------------------------------------------------------------------
// src/analyze.js — the tracer-driver wrappers (slice 2, port run 7):
// analyzeTrace / analyzeTraceAsync / analyzeModule. Each traces a
// program and analyzes the trace in one call, returning
// { events, result, analysis }.
//
// The tracer is the host facility here, as acorn was for
// inspectSource in slice 1: the JavaScript instrumenter has no
// native counterpart (module 1's native runtime traces compiled
// C++, a different surface), so a node helper runs the repo's own
// built bundle (dist/iroh-node.js) and calls the real wrapper —
// which is also what gives the port the wrappers' exact output
// contract: the traced program's prints land on the helper's stderr
// (the JS wrappers redirect them there; see src/utils.js), never in
// the JSON channel. The helper returns only { events, result }; the
// analysis is computed natively by analyze() above, from those
// events, with the wrappers' options plumbing mirrored in
// analyzeTraceImpl below: analyzeOptions = options.analyze || {},
// and its source defaults to the code being traced. The helper's
// stderr is captured and returned as programOutput — that is where
// the JS caller's stderr redirect surfaces in this port.
//
// Options travel to the helper as JSON (the port's options are
// iroh::Json throughout), so trace options must be JSON-shaped, as
// they are in the JS tests. When the traced program throws, the JS
// wrapper throws with the events attached; the port reports that as
// ok == false, the message in error, and whatever events the helper
// could attach in events.
// ------------------------------------------------------------------

struct AnalyzeTraceOutcome {
  bool ok = false;
  Json events;                // the trace's events (array on success)
  Json result;                // the program's completion value, JSON-shaped
  Json analysis;              // the native analyze() document (on success)
  std::string programOutput;  // the traced program's prints (its stderr)
  std::string error;          // trace/helper failure text, when !ok
};

namespace detail {

inline const char* analyzeTraceHelper() {
  return R"HELPER("use strict";
var fs = require("fs");
var root = process.argv[2];
var jobFile = process.argv[3];
var Iroh = require(root + "/dist/iroh-node.js");
var job = JSON.parse(fs.readFileSync(jobFile, "utf8"));
function emit(doc) { process.stdout.write(JSON.stringify(doc) + "\n"); }
function run() {
  if (job.mode === "trace") return Promise.resolve(Iroh.analyzeTrace(job.code, job.options));
  if (job.mode === "traceAsync") return Iroh.analyzeTraceAsync(job.code, job.options);
  return Iroh.analyzeModule(job.code, job.options);
}
var pending;
try {
  pending = run();
} catch (e) {
  pending = Promise.reject(e);
}
pending.then(function(out) {
  emit({ events: out.events, result: out.result });
}, function(e) {
  emit({ __iroh_error: (e && e.message) || String(e), events: (e && e.events) || null });
});
)HELPER";
}

// Runs the trace helper for one wrapper call. On success fills
// `events` and `result` and returns true. The traced program's
// prints are read from the helper's stderr into `programOutput`
// either way. On failure returns false with `error` set; `events`
// still carries whatever the helper attached to the throw.
inline bool runAnalyzeTraceHelper(const char* mode, const std::string& code,
                                  const Json& options,
                                  const AnalyzePortOptions& port,
                                  Json& events, Json& result,
                                  std::string& programOutput,
                                  std::string& error) {
  std::string root = analyzeResolveRoot(port);
  const char* tmp = std::getenv("TMPDIR");
  std::string dir = tmp ? tmp : "/tmp";
  std::string base = dir + "/iroh_analyze_trace_" +
                     std::to_string(static_cast<long long>(::getpid()));
  std::string helperFile = base + ".js";
  std::string jobFile = base + ".job.json";
  std::string errFile = base + ".stderr.txt";
  Json::Object jobObj;
  jobObj.emplace_back("mode", mkJsonStr(mode));
  jobObj.emplace_back("code", mkJsonStr(code));
  jobObj.emplace_back("options", options);
  if (!writeTextFile(helperFile, analyzeTraceHelper()) ||
      !writeTextFile(jobFile,
                     analyzeJsonStringify(mkJsonObj(std::move(jobObj))))) {
    error = "could not write the trace helper files";
    return false;
  }
  std::string cmd = "node " + shellQuote(helperFile) + " " + shellQuote(root) +
                    " " + shellQuote(jobFile) + " 2>" + shellQuote(errFile);
  std::string out;
  std::FILE* pipe = ::popen(cmd.c_str(), "r");
  if (pipe) {
    char buf[8192];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), pipe)) > 0) out.append(buf, n);
    ::pclose(pipe);
  }
  std::FILE* ef = std::fopen(errFile.c_str(), "rb");
  if (ef) {
    char buf[8192];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), ef)) > 0) {
      programOutput.append(buf, n);
    }
    std::fclose(ef);
  }
  std::remove(helperFile.c_str());
  std::remove(jobFile.c_str());
  std::remove(errFile.c_str());
  if (out.empty()) {
    error = "the trace helper produced no output";
    return false;
  }
  Json doc;
  try {
    doc = JsonParser(out).parse();
  } catch (...) {
    error = "the trace helper's output did not parse";
    return false;
  }
  if (!doc.is_object()) {
    error = "the trace helper's output was not an object";
    return false;
  }
  const Json& errv = doc["__iroh_error"];
  if (errv.is_string()) {
    error = errv.as_string();
    events = doc["events"];
    return false;
  }
  events = doc["events"];
  result = doc["result"];
  return true;
}

inline AnalyzeTraceOutcome analyzeTraceImpl(const char* mode,
                                              const std::string& code,
                                              const Json& options,
                                              const AnalyzePortOptions& port) {
  AnalyzeTraceOutcome out;
  Json events, result;
  std::string error;
  if (!runAnalyzeTraceHelper(mode, code, options, port, events, result,
                             out.programOutput, error)) {
    out.events = events;
    out.error = error;
    return out;
  }
  // The wrappers' options plumbing (src/analyze.js):
  // analyzeOptions = options.analyze || {}, with source defaulting
  // to the code being traced (a source explicitly given — even null —
  // is kept, as in JS, where only `undefined` triggers the default).
  Json analyzeOptions = mkJsonObj(Json::Object{});
  if (options.is_object()) {
    const Json& a = options["analyze"];
    if (a.is_object()) analyzeOptions = a;
  }
  if (!analyzeOptions.has("source")) {
    objSet(analyzeOptions, "source", mkJsonStr(code));
  }
  out.events = events;
  out.result = result;
  out.analysis = analyze(events, analyzeOptions, port);
  out.ok = true;
  return out;
}

}  // namespace detail

// Trace a script and analyze it in one call (src/analyze.js's
// analyzeTrace): { events, result, analysis }, the program's prints
// in programOutput.
inline AnalyzeTraceOutcome analyzeTrace(const std::string& code,
                                        const Json& options,
                                        const AnalyzePortOptions& port) {
  return detail::analyzeTraceImpl("trace", code, options, port);
}

// The async version (top-level await), via traceAsync. The
// asynchrony lives inside the helper; the port's call is blocking.
inline AnalyzeTraceOutcome analyzeTraceAsync(const std::string& code,
                                             const Json& options,
                                             const AnalyzePortOptions& port) {
  return detail::analyzeTraceImpl("traceAsync", code, options, port);
}

// The module version, via traceModule (Node only, as in JS).
inline AnalyzeTraceOutcome analyzeModule(const std::string& code,
                                         const Json& options,
                                         const AnalyzePortOptions& port) {
  return detail::analyzeTraceImpl("module", code, options, port);
}

}  // namespace iroh

#endif  // IROH_ANALYZE_HPP
