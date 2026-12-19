// IrohRedux translator — the translate() dispatch (C++ port).
//
// A behaviour-for-behaviour port of the exported `translate`
// function in src/translate.js: language validation (in the JS
// order — target, then sameness, then source), the direct legs
// (JavaScript out of any source, any target out of JavaScript),
// and the two-hop composition via JavaScript for every other
// pair. The JavaScript implementation remains the reference.
//
// translateAsync has no separate port: it is the same
// composition returning a promise, and in C++ the synchronous
// call is the whole surface. (One JS divergence is noted for the
// record: translateAsync skips the unknown-target / same-language
// validation for the python/irohscript/basic sources and runs
// the first leg before looking at `to`; translate() — the port
// target — validates first.)
//
// Usage:
//   #include "iroh_translate_dispatch.hpp"
//   iroh::translate::TranslateOptions o;
//   o.from = "basic"; o.hasTo = true; o.to = "python";
//   o.bridge.irohscriptHome = "..."; o.js.repoRoot = "...";
//   iroh::translate::Result r = iroh::translate::translate(src, o);

#ifndef IROH_TRANSLATE_DISPATCH_HPP
#define IROH_TRANSLATE_DISPATCH_HPP

#include <stdexcept>
#include <string>
#include <vector>

#include "iroh_translate.hpp"
#include "iroh_translate_iroh.hpp"
#include "iroh_translate_js.hpp"
#include "iroh_translate_py.hpp"

namespace iroh {
namespace translate {

// The JS options object, split by leg family: `js` carries the
// JavaScript-source options (repoRoot / evidence / verify /
// types), `bridge` the IrohScript/BASIC bridge option
// (irohscriptHome). `from` defaults to "javascript" exactly as
// in JS (a falsy from — here, an empty string — defaults too).
// `to` has no default in JS: hasTo=false models an absent
// options.to, which the JS validation reports as 'undefined'.
struct TranslateOptions {
  std::string from;
  bool hasTo = false;
  std::string to;
  JsOptions js;
  BridgeOptions bridge;
};

namespace detail {

inline bool isLanguage(const std::string& s) {
  return s == "javascript" || s == "python" || s == "cpp" ||
         s == "irohscript" || s == "basic";
}

// translateToJS: any source -> JavaScript.
inline Result dispatch_to_js(const std::string& code, const std::string& from,
                             const TranslateOptions& options) {
  if (from == "python") return translate_py_to_js(code);
  if (from == "cpp") return translate_cpp_to_js(code);
  if (from == "irohscript")
    return translate_irohscript_to_js(code, options.bridge);
  if (from == "basic") return translate_basic_to_js(code, options.bridge);
  // Unreachable through translate() (the source is validated
  // first); kept so the route fails the way the JS one does.
  throw std::runtime_error("Iroh.translate: unknown source '" + from + "'");
}

// translateFromJS: JavaScript -> any target.
inline Result dispatch_from_js(const std::string& code, const std::string& to,
                               const TranslateOptions& options) {
  if (to == "python") return translate_js_to_python(code, options.js);
  if (to == "cpp") return translate_js_to_cpp(code, options.js);
  if (to == "irohscript")
    return translate_js_to_irohscript(code, options.js);
  if (to == "basic") return translate_js_to_basic(code, options.js);
  // Unreachable through translate() (the target is validated
  // first, and javascript is excluded by the sameness check).
  throw std::runtime_error("Iroh.translate: unknown target '" + to + "'");
}

}  // namespace detail

inline Result translate(const std::string& code,
                        const TranslateOptions& options) {
  std::string from = options.from.empty() ? "javascript" : options.from;
  std::string to = options.hasTo ? options.to : "undefined";
  if (!detail::isLanguage(to)) {
    throw std::runtime_error(
        "Iroh.translate: unknown target '" + to +
        "' — use 'python', 'cpp', 'javascript', 'irohscript' or 'basic'");
  }
  if (from == to) {
    throw std::runtime_error("Iroh.translate: from and to are both '" + from +
                             "'");
  }
  if (!detail::isLanguage(from)) {
    throw std::runtime_error(
        "Iroh.translate: unknown source '" + from +
        "' — use 'javascript', 'python', 'cpp', 'irohscript' or 'basic'");
  }
  // Direct legs: JavaScript out of any source, or any target out
  // of JavaScript.
  if (from == "javascript") {
    return detail::dispatch_from_js(code, to, options);
  }
  if (to == "javascript") {
    return detail::dispatch_to_js(code, from, options);
  }
  // Two-hop via JavaScript: the first leg produces JavaScript
  // (which the second leg then traces for its types, exactly as
  // the direct JavaScript leg does). The report says so, and the
  // first leg's assumptions and notes ride along.
  Result first = detail::dispatch_to_js(code, from, options);
  if (!first.report.ok) {
    first.report.to = to;
    first.report.notes.push_back(
        "two-hop via JavaScript stopped at the first leg (" + from +
        " -> JavaScript)");
    return first;
  }
  Result out = detail::dispatch_from_js(first.code, to, options);
  out.report.from = from;
  bool evidenceNone =
      options.js.evidenceSet && options.js.evidence == "none";
  out.report.notes.push_back(
      evidenceNone
          ? "Translated " + from +
                " -> JavaScript -> " + to +
                " (two-hop: the JavaScript in the middle is NOT traced — "
                "evidence: 'none', so types come from static inference or "
                "hints only)."
          : "Translated " + from +
                " -> JavaScript -> " + to +
                " (two-hop: the JavaScript in the middle is traced for its "
                "types, exactly as the direct JavaScript leg is).");
  std::vector<Assumption> assumptions = first.report.assumptions;
  assumptions.insert(assumptions.end(), out.report.assumptions.begin(),
                     out.report.assumptions.end());
  out.report.assumptions = assumptions;
  std::vector<std::string> notes = first.report.notes;
  notes.insert(notes.end(), out.report.notes.begin(), out.report.notes.end());
  out.report.notes = notes;
  return out;
}

}  // namespace translate
}  // namespace iroh

#endif  // IROH_TRANSLATE_DISPATCH_HPP
