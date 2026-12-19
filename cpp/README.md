# Iroh for C++

Trace JavaScript at runtime from C++, through the IrohRedux CLI.
Header-only, C++17, no third-party dependencies (a minimal JSON parser is
included in the header).

```cpp
#include "iroh.hpp"

iroh::Client client;
auto trace = client.run(
    "function factorial(n) {"
    "  if (n === 0) return 1;"
    "  return n * factorial(n - 1);"
    "}; factorial(3);",
    {"CALL", "IF"});
// trace.result.as_number() == 6
// trace.events: FUNCTION_CALL / FUNCTION_CALL_END / IF_TEST / ...
```

## Build

```sh
make          # builds example and test_client
make test     # runs the tests
./example     # prints the factorial trace
```

Run from the repo root so `./cli/iroh.js` is found, or set `IROH_CLI`.

## API

- `iroh::Client()` — finds the CLI via `IROH_CLI`, else `./cli/iroh.js`,
  `../cli/iroh.js`, `../../cli/iroh.js`. Node binary via `IROH_NODE`.
- `run(code, events = {})` — trace JavaScript source, return an
  `iroh::Trace` with `.events` (a vector of `iroh::Json`) and `.result`.
  `events` filters by category, e.g. `{"CALL", "IF"}`; empty means all.
- `run_file(path, events = {})` — same, for a file.
- `iroh::TraceError` — thrown on a parse or runtime error, with `.name`
  (e.g. `"SyntaxError"`) and `.events` (the events that fired first).
- `iroh::Json` — the parsed JSON value: `.as_string()`, `.as_number()`,
  `.as_bool()`, `.as_array()`, `.as_object()`, `["key"]`, `.has(key)`.

## Trace C++ natively (0.9.0)

- `iroh::native::Tracer()` — finds the runtime `cpp/iroh_trace_rt.cpp`
  via `IROH_TRACE_RT`, else `./cpp/`, `../cpp/`, `../../cpp/`. Compiler
  via `IROH_CXX` (default `g++`).
- `trace_code(code)` / `trace_file(path)` — compile the program with
  `-finstrument-functions -rdynamic -O0`, link it against the runtime,
  run it, and return an `iroh::NativeTrace` with `.events` (the parsed
  stderr JSONL) and `.exit_code` (the program's exit code; `has_exit_code`
  false when the program was killed by a signal). Throws `TraceError` on
  a compile failure or a signal death.
- `trace_code` / `trace_file` with a `std::set<std::string>` of
  categories filter the events by category the same way `run()` does
  (e.g. `{"CALL"}` keeps FUNCTION_CALL and FUNCTION_CALL_END).

Function-level only in v1: `-finstrument-functions` gives no
loop/branch/line events, so coverage is honestly low (2 of 30
categories). Names resolve via `dladdr` + `__cxa_demangle`; unresolved
names are `null` with the raw `address`, never a faked name. Single
`.cpp` file, `-O0` only (inlined functions get no hooks). See the 0.9.0
CHANGELOG entry.

## Translate C++ to JavaScript natively (C++ port, slice 1)

- `#include "iroh_translate.hpp"` — a native port of the
  C++ -> JavaScript leg of `src/translate.js` (the scoped subset
  parser and its emitter), behaviour-for-behaviour with the JS
  implementation, which remains the reference.
- `iroh::translate::translate_cpp_to_js(code)` — returns an
  `iroh::translate::Result` with `.code` (the emitted JavaScript)
  and `.report` (the same shape the JS report carries for this leg:
  `ok`, `from`, `to`, `staticOnly`, `clean`, `assumptions`,
  `unsupported`, `notes`). Constructs outside the v1 subset are
  reported in `unsupported`, never silently mistranslated.
- Tokenizer errors (e.g. an unterminated string literal) and
  parser errors alike produce the report-plus-throwing-stub
  result, as in JS — the driver constructs the parser inside its
  error handling, so neither escapes the call.
- The other legs (JavaScript -> *, IrohScript / BASIC ->
  JavaScript) are not ported yet. `test_translate.cpp` (in
  `make test`) checks the port against the JS suite's
  C++ -> JavaScript cases and the JS implementation's own emitted
  text. (Run 3 fixed, on both sides, the divergences from real
  C++ that slice 1 originally replicated: operator precedence in
  the subset parser, `substr` mapped to JS `substring`,
  uninitialised default vector/string bindings, tokenizer errors
  escaping the call, and suffixed literals emitting as NaN.)

## Translate Python to JavaScript natively (C++ port, slice 2)

- `#include "iroh_translate_py.hpp"` — a native port of the
  Python -> JavaScript leg of `src/translate.js`, behaviour-for-
  behaviour with the JS implementation, which remains the
  reference. The Python AST arrives the same way it does in JS:
  a stdlib-only Python helper (embedded verbatim in the header)
  parses the source with `ast` and prints the AST as JSON; the
  port runs it via `python3 -c` with the source on stdin and
  parses the JSON with the header-only `JsonParser` from
  `iroh.hpp`. `python3` must be on PATH, exactly as in JS.
- `iroh::translate::translate_py_to_js(code)` — returns the same
  `Result` shape as slice 1. Like JS, this leg is static-only
  (no tracer for Python) and a Python syntax error throws
  `std::runtime_error` carrying the JS message
  (`Iroh.translate: Python parse failed: ...`) rather than
  returning the graceful fallback.
- `test_translate_py.cpp` (in `make test`) checks the port
  against the JS suite's seven Python -> JavaScript cases
  verbatim — emitted text, node run, and python3 original — plus
  the suite's report cases and exact-text probes. Open slices
  were once a deliberate bug-pin here (the pre-fix JS emitter
  emitted `xs.slice(, 2)` for `xs[:2]`, unparseable under an
  ok:true report); the JS fix landed in run 5, and the probes
  now assert the corrected per-bound emission
  (`xs.slice(0, 2)`, `xs.slice(1)`, `xs.slice()`) and run it.

## Translate IrohScript / BASIC to JavaScript natively (C++ port, slice 3)

- `#include "iroh_translate_iroh.hpp"` — a native port of the
  IrohScript -> JavaScript and BASIC -> JavaScript legs of
  `src/translate.js`, behaviour-for-behaviour with the JS
  implementation, which remains the reference. The ASTs arrive
  the same way they do in JS: the bridge's embedded stdlib-only
  Python helpers (verbatim in the header) compile the source
  with the IrohScript bootstrap / parse it with basic.py and
  print the AST as JSON; the port runs them via
  `python3 -c <helper> <irohscript-home>` with the source on
  stdin. Homes resolve in the JS order (explicit option,
  `IROHSCRIPT_HOME`, `<cwd>/irohscript`, `<cwd>`); `python3`
  must be on PATH, exactly as in JS.
- `iroh::translate::translate_irohscript_to_js(code, options)`
  and `iroh::translate::translate_basic_to_js(code, options)` —
  the same `Result` shape as slices 1–2. Both legs are
  static-only, and a source that fails to compile throws
  `std::runtime_error` carrying the JS message
  (`Iroh.translate: IrohScript failed: CompileError: ...`).
- `test_translate_iroh.cpp` (in `make test`) checks the port
  against the JS suite's IrohScript/BASIC cases verbatim —
  emitted text and the full report against the oracle, node runs
  of the emitted code, and basic.py interpreter parity where the
  suite checks it — including the pc-dispatch GOTO machine, the
  flat program-wide namespace hoists, and the print-parity pack.

## Translate JavaScript to Python / C++ natively (C++ port, slice 4)

- `#include "iroh_translate_js.hpp"` — a native port of the
  JavaScript-out legs of `src/translate.js` (`translateFromJS`
  with the shared `makeJSEmitter`), behaviour-for-behaviour with
  the JS implementation, which remains the reference. The acorn
  AST and the tracer evidence arrive the way slice 2's Python
  AST did — by invoking the host tool: an embedded Node helper
  parses the source with the repo's own acorn (same options and
  module fallback as `utils.parse`) and runs the program through
  the repo's public `Iroh.trace()` with console output silenced
  and `process.exit` stubbed to the `__iroh_end` sentinel,
  exactly as `translateFromJS` sets the run up. Everything
  downstream of the AST + events — `buildTraceEnv`, `inferType`,
  `precedence`, the emitter, the Python verify block — is native
  C++. The helper needs the repo root (`JsOptions.repoRoot`,
  else `IROH_REPO_ROOT`, else the cwd) and `node` on PATH.
- `iroh::translate::translate_js_to_python(code, options)` and
  `iroh::translate::translate_js_to_cpp(code, options)` — the
  same `Result` shape as slices 1–3, plus the report's verify
  block. Options mirror the JS ones: `evidence` ('trace' /
  'none'), `verify` (false opts out of the Python run), and
  `types` hints. A parse failure or a bad evidence value throws
  `std::runtime_error`, as in JS.
- `test_translate_js.cpp` (in `make test`) checks the Python
  target against 51 oracle-generated cases from the JS suite —
  emitted text and the full report (clean / assumptions /
  unsupported / notes / verify), the emitted Python run under
  python3 against the original's node stdout — including the
  template-literal pack, the evidence cases, and the A10
  logical-operator / division value-parity packs.
- `test_translate_jscpp.cpp` (in `make test`) checks the C++
  target against 28 oracle-generated cases from the same suite —
  the checkBothWays C++ halves (compiled with g++ -std=c++17
  and run), the cross-call type-conflict refusals, the type-hint
  cases, the `<cmath>`-exactly-once header, and the
  process.exit / trace-evidence cases.

## Translate JavaScript to IrohScript / BASIC natively (C++ port, slice 6)

- The same header (`iroh_translate_js.hpp`) also ports
  `makeIrohJSEmitter`, the one emitter behind both BASIC-family
  targets, on top of the slice-4 front half (acorn AST + tracer
  evidence via the embedded Node helper; `buildTraceEnv` /
  `inferType` / `precedence` shared with the Python/C++ legs).
  The IrohScript type annotations ride `irohTypeOfCpp`, the
  C++-type → IrohScript-type map (`std::vector<int>` →
  `Vector<Int>`). BASIC functions become GOSUB subroutines
  numbered from 1000 in steps of 1000, calls in expressions are
  lifted through `__tmp` / `__arg` / `__ret_` temporaries, the
  A5 do-while lowers through a minted `__do_while_flag_<n>`
  (collision-proofed against every name in the program), and
  the A6 for-of walks array/string literals by unrolling
  (IrohScript) or by DIM index (BASIC). Constructs with no
  honest equivalent stay loud stubs, exactly as in JS.
- `iroh::translate::translate_js_to_irohscript(code, options)`
  and `iroh::translate::translate_js_to_basic(code, options)` —
  the same `Result` shape and options as slices 4–5; the
  report's verify block carries the JS implementation's
  "only implemented for the Python leg" reason, as in JS.
- `test_translate_jsiroh.cpp` (in `make test`) checks both
  targets against 37 oracle-generated cases from the JS suite —
  emitted text and the full report JSON — including the A5
  do-while family (collision and nesting), the A6 for-of pack,
  and the honest-stub cases; emitted programs run under the
  suite's own interpreters (the IrohScript CLI, basic.py)
  against the suite's expected stdout.

## Translate between any two languages (C++ port, slice 7)

- `#include "iroh_translate_dispatch.hpp"` — a native port of
  the exported `translate()` in `src/translate.js`, completing
  the translator: every ordered pair of the five languages
  (JavaScript, Python, C++, IrohScript, BASIC) now routes
  through the C++ legs. Validation matches the JS order and
  messages exactly (unknown target — an absent target reports
  as 'undefined' — then from === to, then unknown source);
  direct pairs take their leg, and every other pair composes
  two-hop via JavaScript, with the first leg's assumptions and
  notes riding along, the two-hop note appended (in its
  traced and evidence:'none' wordings), and a failed first leg
  returned as-is with `report.to` rewritten and the stop note
  appended — all exactly as in JS. `TranslateOptions` splits
  the JS options object by leg family (`js` for the
  JavaScript-source options, `bridge` for irohscriptHome);
  `from` defaults to JavaScript. `translateAsync` has no
  separate port: it is the same composition returning a
  promise, so the synchronous call is the whole C++ surface.
- `test_translate_dispatch.cpp` (in `make test`) checks the
  dispatch against 17 oracle-generated cases from the JS
  suite — emitted text and the full report JSON — covering
  two-hop round-trips in both directions (IrohScript → Python,
  Python → IrohScript, the BASIC hot loop → Python at 11325,
  C++ → Python, Python → BASIC), the BASIC-with-END pack
  across all three second hops, the A4/A5 WHILE packs, the
  stopped-first-leg case, one direct leg through the dispatch,
  and the five validation throws.

## Analyze a trace natively (C++ port, analyze slice 1)

- `#include "iroh_analyze.hpp"` — a native port of
  `analyze(events, options)` in `src/analyze.js`, complete:
  all six finding types (HOT_LOOP, ZERO_ITERATION_LOOP,
  DEEP_RECURSION, REPEATED_SEQUENCE, ONE_SIDED_BRANCH,
  THROWING_PATH), the unclosed-frames note, and the full
  toolkit scorecard (coverage with the per-tracer reachable
  denominators, fidelity with source blind spots, overhead
  with its stated denominator), plus the neuron it depends
  on — `extractFeatures` / `classifyWindow` from
  `src/neurons.js` with the trained default weights from
  `personality-matrix.json` — and the category tables from
  `src/labels.js`. The result is an `iroh::Json` in the JS
  key order throughout; `analyzeJsonStringify` renders it
  with ECMAScript number formatting, so the document matches
  the JS oracle byte for byte on the battery. One subprocess
  surface, per the translator slices' precedent:
  `inspectSource` needs an acorn parse of `options.source`,
  obtained from a node helper using the repo's own
  `node_modules/acorn` under `src/utils.js` parse()'s exact
  options (no module retry — a module source yields null
  statements, as in JS); the statement/blind-spot walk itself
  is native. The wrappers and `train()` follow in slice 2,
  below.
- `test_analyze.cpp` (in `make test`) checks the port
  against 35 oracle-generated cases mirroring
  `tests/analyze.test.js` — the full analysis document,
  exactly — covering every finding code firing and not
  firing, threshold boundaries and raised thresholds, the
  scorecard's source/no-source pair, blind-spot counting,
  the empty trace, unclosed and completed generators, and
  the F4 coverage denominators for all five languages plus
  an unknown one on hand-built event lists.

## Analyze wrappers and perceptron training (C++ port, analyze slice 2)

- Slice 2 completes the analyze module. `iroh_analyze.hpp`
  gains the full perceptron (`Perceptron::defaultModel` /
  `fromWeights`, `predictArray` / `predictFeatures`, and
  `train()` — the classic in-order update with the zero-error
  early stop, returning the update count; the label is read
  off the four-decimal-rounded score, so a raw −0.00001 still
  reads "hot", as in `src/neurons.js`) and the tracer-driver
  wrappers `analyzeTrace` / `analyzeTraceAsync` /
  `analyzeModule`, returning `{ events, result, analysis }`
  with the analysis computed natively by slice 1's `analyze()`.
  The tracer is the host facility, as acorn was for
  `inspectSource`: a node helper runs the repo's own
  `dist/iroh-node.js` and calls the real wrapper, so the
  traced program's prints land on the helper's stderr exactly
  as the JS wrappers redirect them — the port captures that
  channel as the outcome's `programOutput`. Options travel as
  JSON; the wrappers' plumbing (`options.analyze`, with
  `source` defaulting to the traced code) is mirrored
  natively.
- `test_analyze_trace.cpp` (in `make test`) checks the
  wrappers against 8 oracle-generated cases mirroring
  `tests/analyze.test.js` — hot loop in one call, top-level
  await, both stdout-discipline tests, the module, a raised
  threshold and an explicit source through the wrapper. The
  two stdout cases' event streams are not compared byte for
  byte: a program that reads `process` gets a MEMBER_EXPR
  event snapshotting the host process (argv, pid, loaded
  modules), which no two host processes share — the JS
  oracle asserts channel discipline only there, and the
  battery mirrors it (result, program output, the full
  analysis, and summary.events == events.length).
- `test_neurons.cpp` (in `make test`) checks `train()` and
  predict against oracle-generated expectations:
  `tests/analyze.test.js`'s synthetic task learned from a
  zero start (explicit and default arguments, one epoch,
  retrain-after-convergence, twin determinism), object-form
  samples through `featuresToArray`, a contradictory set
  that never converges, and the rounded-score predict edge.
