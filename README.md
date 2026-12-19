![IrohRedux — Watch your code run. Change it while it runs.](assets/banner.png)

<p align="center">
  <a href="https://github.com/andyle777/IrohRedux/blob/master/LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue.svg?style=flat-square" alt="License: MIT" /></a>
  <img src="https://img.shields.io/badge/version-1.1.0-orange.svg?style=flat-square" alt="Version 1.1.0" />
  <img src="https://img.shields.io/badge/node-%3E%3D%2018-339933.svg?style=flat-square" alt="Node >= 18" />
  <img src="https://img.shields.io/badge/python-%3E%3D%203.9-3776AB.svg?style=flat-square" alt="Python >= 3.9" />
  <img src="https://img.shields.io/badge/C%2B%2B-17-00599C.svg?style=flat-square" alt="C++17" />
  <img src="https://img.shields.io/badge/TypeScript-types-3178C6.svg?style=flat-square" alt="TypeScript types included" />
  <img src="https://img.shields.io/badge/tests-999%20passing-brightgreen.svg?style=flat-square" alt="999 tests passing" />
</p>

<p align="center">
  <b>Watch your code run. Change it while it runs.</b><br/>
  <a href="//github.com/andyle777/IrohRedux/blob/master/GETTING_STARTED.md">Getting Started</a> ·
  <a href="//github.com/andyle777/IrohRedux/blob/master/API.md">API</a> ·
  <a href="//github.com/andyle777/IrohRedux/blob/master/CHANGELOG.md">Changelog</a> ·
  <a href="https://github.com/andyle777/IrohRedux/releases">Releases</a>
</p>

---

# FOR HUMANS

## What it is

IrohRedux runs your program and tells you what actually happened.
Which functions were called with what. Which branches were taken.
What every variable held, moment by moment.

Then it lets you change values mid-flight and watch the program react.

It traces JavaScript, Python, C++, IrohScript and BASIC through one
engine and one event format. It analyzes the trace into findings
(hot loops, deep recursion, one-sided branches, throwing paths).
It translates programs between all five languages. It can find the
inputs that drive a program down each branch.

No LLM. No network. Deterministic rules over a trace.

The original Iroh 0.3.0 (2018) lives in `original-iroh/`, preserved
untouched. IrohRedux is the fork that builds on it. The core idea is
Felix Maier's.

## Install

Download from the
[Releases page](https://github.com/andyle777/IrohRedux/releases).
No Node install needed for the binaries.

- **Windows, Linux, macOS:** the EXE for your system. Download, run.
  The EXE embeds its own Node runtime, version 18.5.0 — the same
  floor the npm package asks for (Node >= 18). `iroh --version`
  prints the runtime actually embedded.
- **Android:** the APK. Install it on your phone. JavaScript legs
  only — there is no python3 on Android.

Or install from source (needs Node >= 18):

```sh
git clone https://github.com/andyle777/IrohRedux.git
cd IrohRedux
npm install
npm run dist        # builds dist/iroh-node.js, dist/iroh-node.es.mjs, dist/iroh-browser.js
npm run build:catalog # builds the offline SQLite reference catalog
npm test            # 999 tests: 705 Node + 33 Python + 9 C++ + 252 IrohScript/BASIC
```

The Python client installs with `pip install -e python/`. The C++
client is a single header — just `#include "iroh.hpp"`.

Works offline — no network required. Nothing in the app or the
binaries phones home, checks for updates, or downloads at first run.
The APK manifest does not even request internet permission.

## Run it

One short working example per leg. All five print the same kind of
output: JSON lines, one event per line, then a result line.

**JavaScript** — trace a program, stream the events:

```sh
node cli/iroh.js program.js --events CALL,IF
```

```json
{"type":"event","event":"FUNCTION_CALL","category":"CALL","trigger":"before","language":"javascript","hash":11,"indent":1,"name":"factorial","arguments":[3],"external":false}
{"type":"event","event":"FUNCTION_CALL_END","category":"CALL","trigger":"after","language":"javascript","hash":11,"indent":1,"name":"factorial","return":6,"arguments":[3],"external":false}
{"type":"result","value":6}
```

Or take the whole analysis in one document, no event flood:

```sh
node cli/iroh.js program.js --scan
```

**Python** — trace Python itself:

```python
from iroh import trace_python, scan_python

events, _ = trace_python("def f(n):\n    return f(n-1) if n else 1\n\nf(3)\n")
scan = scan_python("s = 0\nfor i in range(150):\n    s += i\n")
scan["findings"][0]["code"]  # "HOT_LOOP"
```

Or the CLI directly: `node cli/iroh.js program.py --analyze`.
Needs python3 on PATH. Stdlib only.

**C++** — trace C++ itself:

```sh
node cli/iroh.js program.cpp --scan
```

Needs g++. Function-level only: `-finstrument-functions` gives no
loop or branch events, so a C++ trace fires 2 categories (CALL and
FUNCTION) and reads "2 of 30" — complete for its tracer, not 28
short. (Per-language reachable sets were added to this line by
the December 2026 backport — see "Reachable categories" below.)

**IrohScript** — the project's own language (spec in `irohscript/`):

```sh
node cli/iroh.js program.iroh --analyze   # or --scan, --live
```

**BASIC:**

```sh
node cli/iroh.js program.bas --analyze    # or --scan, --live
```

**Translate** a program to another language:

```sh
node cli/iroh.js program.js --translate python
```

**Direct** a runaway loop while it runs:

```sh
node cli/iroh.js program.js --direct
```

**Check the box:**

```sh
iroh --version      # version, dist hash, embedded runtime
```

(`iroh doctor` and `iroh capabilities` were added to this line
by the December 2026 backport. `--version` is the one-line
self-report.)

## What works / what doesn't

Honest limits, in one place.

- **Android:** JavaScript legs only. No python3, no g++ on the
  phone, so Python, C++, IrohScript and BASIC cannot run there.
  The app says so on its status line. There is no remote-execution
  service for the non-JS legs in this generation — that is a
  follow-up, not a feature here. (The phone-as-server feature
  was added to this line by the December 2026 backport — see
  SERVER.md — but it delegates legs to a node on the same
  network; it is not a hosted remote-execution service.)
- **Windows, Linux, macOS EXEs:** the bundled runtime is Node
  18.5.0, matching the npm package floor (Node >= 18).
- **Python, C++, IrohScript, BASIC legs:** need python3 (and g++
  for C++) on the machine. The JavaScript legs run fully standalone.
- **APK:** arm64 only, debug-signed (side-load only; a rebuild on
  another machine forces an uninstall first). The bundled Node
  is v26.13.1 and the binary is 16 KB page safe (measured: PT_LOAD
  alignment 0x4000).
- **IrohScript:** the conditional `LOOP <Bool-expr> ... END` runs
  and traces since Amendment A1 (2026-11-21): test-first like IF,
  one LOOP_TEST per test plus one LOOP_ENTER per loop instance, so
  `HOT_LOOP` and `ZERO_ITERATION_LOOP` do fire for IrohScript. The
  legacy bare `LOOP ... END` has no exit rule in the spec and still
  errors when executed. The lowering patch (Amendment A2, same day)
  took the rest: the conditional LOOP goes to JavaScript as `while`
  in `translate()` and `compileIrohscript()`, and a JavaScript
  `while` comes back as `LOOP <Bool> ... END LOOP`. The for-desugar
  patch (Amendment A3, later still) took the for-loop too: a
  JavaScript `for` desugars into the init statement, `LOOP <test>`
  (True when there is no test), the body, the update statement and
  `END LOOP` — the JavaScript definition of the construct, so the
  init-once/test-before-body/update-after-body ordering is exact;
  and since the flag patch (Amendment A5, 2026-11-22) a JavaScript
  do-while lowers too, through a minted Bool flag (`LET
  __do_while_flag_N : Bool = TRUE`, `LOOP <flag>`, the body,
  `<flag> = <test>`, `END LOOP` — the body runs once before the
  first test either way, and the test runs once per pass, so
  runs match the JavaScript exactly; the minted name is checked
  against the program's identifier set so it cannot collide). The
  for-of patch (Amendment A6, same day) unrolls the literals: a
  JavaScript `for-of` over an array or string literal lowers to
  one pass per item (the first pass declares the loop variable,
  later passes re-assign it — the flat-scope re-binding the
  for-desugar makes), because the language has no array type at
  all; a runtime iterable stays a loud stub, and `for-in` stays a
  loud stub on every leg by design (objects are outside every v1
  target surface).
- **BASIC:** GOTO has no event category, so GOTO loops are invisible
  in the trace (FOR/NEXT is the observable loop). DIM and array
  reads have no events either. The WHILE/WEND patch (Amendment A4,
  same day as A3) opens the classic column: a JavaScript `while`
  lowers to `WHILE ... WEND` and back, round-trip tested through
  the interpreter, and a BASIC WHILE program rides every translate
  leg — JavaScript `while`, Python `while`, the IrohScript `LOOP`
  and C++ `while` (the nested WHILE/WEND round trip and the
  compiled-and-run C++ leg both have execution tests). The one
  loud stub: a call inside a while condition — the WHILE line is
  re-tested every pass and cannot carry the GOSUB a hoisted call
  needs. The for-of patch (Amendment A6, 2026-11-22) opens the
  array walk too: a JavaScript `for-of` over an inline array
  literal mints a hidden `DIM` and walks it `FOR/NEXT`, a variable
  declared with an array literal rides its own `DIM` (a
  translate-time fact — the bootstrap has no LEN at runtime, so
  a reassigned or unknown iterable is a loud stub), calls inside
  the literal ride the GOSUB lifts, and a string literal unrolls
  one pass per character. The same amendment fixed a silent
  divergence on the C++ column: a string literal in a range-for
  decays to a char array whose walk included the NUL terminator;
  it is now wrapped in `std::string`, with an execution test
  that would catch the stray byte. The GOTO lowering (Amendment
  A7, same day) closes the stub the BASIC leg always named as
  its follow-up: a program containing a GOTO lowers its mainline
  to a program-counter dispatch machine (`__pcw: while (true)
  switch (__pc)`, one case per basic block, a case at every valid
  target's line slot — exactly how basic.py's interpreter walks
  its slots). Backward jumps, the IF GOTO shortcut, GOTO out of
  a loop, and re-entered loop headers all round-trip against
  the interpreter; a GOTO into a loop body, into a GOSUB
  subroutine, or inside a subroutine stays a loud stub. The
  single-namespace patch (Amendment A8, same day) makes a GOSUB
  body's variables program-wide, exactly as the interpreter keeps
  them: a name first declared inside a subroutine hoists to a
  program-level `var` initialized 0 (or `""` for string names, how
  an untouched BASIC read evaluates), so a subroutine write is
  visible to the mainline and the dispatch machine alike, and a
  counter persists across calls. GOSUB-free programs keep the
  legacy straight-line output, byte for byte. The unwritten-read
  patch (Amendment A9, same day) gives reads of never-written
  variables their BASIC default: a not-yet-declared name read in
  an expression hoists to a program-level `var` initialized 0
  (or `""` for strings), and a self-referential first
  `LET A = A + 1` or `FOR I = I TO 2` does the same, so the
  lowering matches the interpreter instead of crashing (or
  running zero passes); each hoisted read carries a named report
  note, and programs with no unwritten reads keep the previous
  output byte for byte. On the
  Python leg the value-parity patches (Amendment A10, same day)
  heal the two silent wrong-output classes the adversarial
  battery found: a `&&` / `||` now prints its operand value
  ("0" or "1", not "false" / "true"; homogeneous real booleans
  still print true/false byte for byte), and a division keeps
  its VALUE JS-shaped through the value-level `__iroh_jsdiv`
  helper (the `__iroh_jsmod` doctrine): `6 / 2` prints "3" not
  "3.0", the stray float-ness no longer leaks into `f * 2`, and
  `1e22 / 10` prints "1e+21" exactly like JS. Programs without
  these shapes keep their previous output byte for byte, and
  the C++ leg is untouched. And the nested-FOR flat-scope
  patch (Amendment A11, same day): the inner FOR's loop variable
  hoists to a program-level var instead of a block-scoped `let`
  inside the enclosing loop body, so a read after the loops
  (PRINT I; J) prints the flat value ("43") exactly like the
  interpreter instead of crashing with ReferenceError, and a
  self-referential inner bound (FOR J = J TO 2) keeps its flat
  value across outer passes. The GOSUB and GOTO-machine paths
  already kept flat scope; programs without a nested FOR keep
  their emitted code and report byte for byte. And the nested
  block flat-scope patch (Amendment A12, same day): a LET, DIM
  or INPUT first declared inside a loop or IF body gets the same
  treatment - the name hoists to a program-level var and the
  site becomes a bare assignment, so `FOR A` / `LET X = A` /
  `NEXT A` / `PRINT X` prints the interpreter's flat value ("2")
  instead of crashing with ReferenceError, and the same holds for
  a DIM ("20"), an INPUT ("7,9,9"), a WHILE body ("5"), an IF
  THEN branch ("5") and a string LET ("n2"). And the
  print-parity pass (Amendment A13, same day): a printed or
  stored boolean emits as a ternary to 1/0 and prints "1"/"0"
  like the interpreter's format_value instead of JavaScript
  "true"/"false"; the ',' separator between PRINT values appends
  one space instead of a tab; a trailing ';' or ',' holds the
  line open like basic.py's pending buffer, completing at the
  next line-ending PRINT or a prompted INPUT and flushing at the
  end of the run, in the mainline and inside the GOTO dispatch
  machine alike; and a folded +/- item in a glued PRINT is
  parenthesized so `PRINT "a"; 1 + 2` prints "a3" (the old join
  printed "a12") and `PRINT "a"; 1 = 1` prints "a1".
- **Translate:** `translate()` runs the program for type evidence
  (the `evidence: "none"` static-only opt-out was added to this
  line by the December 2026 backport). The report carries a `verify` block saying whether
  the emitted program was executed and what happened — `ran: null`
  means not attempted, never success.
- **Scores:** every coverage number carries its own denominator,
  and in 1.1.0 the denominator is always 30 — the full category
  model — for every language. A C++ trace firing CALL and FUNCTION
  reads "2 of 30" with 28 missing categories: complete for its
  tracer, but the number reads short. The per-language reachable
  sets that fix this were added to this line by the December 2026
  backport. See the FOR AI section below.

## Releases

Newest first. Hashes live on the release page, not in this file.

- **1.1.0 (patched, 20 Nov 2026) — this tree.** Same version,
  patched in place: no 1.1.2, no version bump. The Python
  translator no longer emits f-strings for template literals
  (concatenation instead — the old output was a SyntaxError on
  Python 3.9–3.11 while the report said ok, and in 1.1.0 the bool
  case was broken too, which 1.1.1 had already fixed as D1).
  Every translate result carries a `verify` block. The APK runs
  its Node runtime from the native library directory (the old
  build could not start on Android 10+: error=13, Permission
  denied). The desktop EXEs are rebuilt from the patched engine.
  The AI bundle is regenerated from the patched engine, with a
  per-file hash manifest and a memory-model note. `iroh --version`
  prints the version, the dist hash, and the runtime actually
  embedded. 645 tests (390 Node + 25 Python + 9 C++ + 221
  IrohScript/BASIC).
- **1.1.0 (20 Nov 2026) — the new release.** The IrohScript
  foundation rework (IrohScript and BASIC trace first-class, the
  five-language translator, the IrohScript compiler with the
  perceptron core in IrohScript), the input synthesiser on the
  live wire, and the redo audit pass (five fresh bugs fixed,
  ES2026 probe fix folded in). 649 tests as shipped (392 Node +
  25 Python + 9 C++ + 223 IrohScript/BASIC — the release tree;
  this patch tree counts 637 at its base commit, ebe22f5).
- **1.0.1 (20 Nov 2026) — the solid base.** The audit-and-patch
  pass over 0.4.0–1.0.0: every known limitation re-read and
  re-probed, the real bugs fixed. 348 tests.

Newer: 1.1.1 exists as a later generation (the trace memory
release, plus its own patch). This tree is the 1.1.0 patch, not
1.1.1 — its fixes are the ones in the table below.

## Compatibility table

Dated 20 Nov 2026. "Present" means the defect is in that
generation as shipped; "patched" means fixed in the 1.1.0 patched
rebuild (same version, this tree). The machine-readable form is
`generations.json` in this repo.

| Defect | 1.0.1 | 1.1.0 | 1.1.0 patched |
|---|---|---|---|
| APK cannot execute its own runtime (error=13) | present | present | fixed (Fix B) |
| Bool interpolation emits an unparsable f-string below 3.12 | present | present | fixed (concatenation) |
| Any interpolation containing a delimiter quote, backslash, brace or colon | present | present | fixed (concatenation) |
| Success reported when the artifact cannot run (no verify field) | present | present | fixed |
| EXE bundles a Node 18.5.0 runtime while metadata claims a newer floor | not applicable (1.0.1/1.1.0 metadata says >= 18) | not applicable | stated honestly (--version + README) |
| AI bundle API text does not document the translate verify field | present | present | fixed (generated from API.md + flag check) |
| No manifest of file hashes in the AI bundle | present | present | fixed |
| APK ships arm64 only, debug cert | present | present | present (unchanged) |

## Learn more

- [Getting Started](GETTING_STARTED.md) — human steps first, then
  the machine-readable reference.
- [API](API.md) — the full API reference, including every CLI flag
  and the translate `verify` block.
- [Changelog](CHANGELOG.md) — what changed, per version.
- [Memory model](docs/memory.md) — the trace memory/state model
  for AI consumers.
- [Offline memory catalog](docs/offline-memory-catalog.md) — the
  portable SQLite reference database and its read-only schema.
- [Personality Matrix](personality-matrix.json) — the inspectable
  hot/normal perceptron weights, feature order, and decision rule.
- [Generations registry](generations.json) — the table above, as JSON.
- [JSON Schemas](schemas/) — CLI event, scan, translation, error, and
  personality-matrix contracts for AI clients.

Build the local AI bundle with `npm run build:ai-bundle -- ./ai-bundle`.
It contains the current release documentation, schemas, the Personality
Matrix JSON, the SQLite offline memory catalog, engine-generated JSON
samples, the Python client, and per-file SHA-256 hashes. The SQLite
catalog is reference data only: it stores no user traces and does not
sync over the network. The JSON model and schemas are the portable
interface for clients without SQLite support; tracing works offline.

---

# FOR AI

Machine-readable facts. Load this section without guessing. If a
fact here disagrees with a prose paragraph above, this section wins
— and the disagreement is a bug; file it.

## Engine identity

- Engine: IrohRedux 1.1.0 (patched in place, 20 Nov 2026).
  No 1.1.2. No version bump.
- `dist/iroh-node.js` SHA-256:
  `38c4493ef663b037bd371a27902d9ab214e7452ebc2288ed8ab7ecee26b3606a`
- The dist is self-contained: the parser and codegen dependencies
  (acorn, acorn-walk, astring) are bundled in, not `require`d at
  runtime. A fresh source checkout runs the CLI with no npm install,
  so a restricted AI sandbox needs nothing but Node on PATH:
  `node cli/iroh.js program.js --analyze`
- `iroh --version` prints `iroh 1.1.0 (engine dist iroh-node.js
  0b13cb174f03, runtime node v18.5.0)` inside a packaged binary
  (runtime is the embedded Node; on npm it is the local node).
- `iroh doctor` (added to this line by the December 2026
  backport) prints the recorded suite summary. `--version`
  is the one-line self-report.

## Legs and artifacts

Availability per artifact. "Local" means the toolchain must exist
on the machine (`python3` on PATH, `g++` on PATH).

| Leg | npm / source | Linux / macOS / Windows EXE | Android APK |
|---|---|---|---|
| JavaScript | yes | yes | yes |
| Python | yes, python3 local | yes, python3 local | no (no python3 on Android) |
| C++ | yes, g++ local | yes, g++ local | no (no g++ on Android) |
| IrohScript | yes, python3 local | yes, python3 local | no |
| BASIC | yes, python3 local | yes, python3 local | no |

- EXE embedded runtime: Node 18.5.0 (pkg 5.8.1, node18 targets).
  npm package requires Node >= 18. The two numbers agree; the
  binary reports the one it runs.
- APK: arm64 only, debug-signed, minSdk 24, targetSdk 34.
  Node runs from `nativeLibraryDir` as `libnode.so` (bundled Node
  v26.13.1, from the Termux build).
- Works offline — no network required. No artifact phones home,
  checks for updates, or downloads at first run. The APK manifest
  requests no permissions. Online availability changes nothing:
  there is no update check to fail.

## CLI flags

Every flag in `iroh --help`. All of them are documented in
`API.md`; CI fails if any flag here is missing from `API.txt`
(the generated text form of `API.md`).

- `--events ALL|CALL,IF,...` — event categories to stream
  (default ALL). `--no-result` — skip the result line.
- `--module` — trace as an ES module (JavaScript only).
- `--analyze` — append an analysis line after the result line.
- `--scan` — one scan line `{ vectors, findings, scores, summary }`
  instead of the event flood. `--include-events` — embed the raw
  events in the scan document (needs `--scan`).
- `--live` — stream live-finding lines as findings trip, then a
  live-summary line.
- `--direct[=throttle|stop]` — run under the runaway-loop guard
  (JavaScript only). Combines with `--analyze`, `--scan`, `--live`.
- `--synthesize --entry <fn> [--seeds '[[5]]'] [--max-runs 50]` —
  generate inputs driving each branch (JavaScript only).
- `--translate python|cpp|irohscript|basic|javascript` — translate
  instead of tracing. `--from python|cpp|irohscript|basic` —
  source language (default: by file extension).
- `--lang python|cpp|javascript|irohscript|basic` — force the
  tracer (default: by file extension).
- `--file <path>` — the program file (same as the positional arg).
- `--version` — one line: version, dist hash, embedded runtime.
- `-h` / `--help` — usage.

(Added to this line by the December 2026 backport:
`--max-events`, the `--verify` CLI flag, `iroh capabilities`,
`iroh doctor`, `iroh serve`, `iroh node`. The translate
*report's* `verify` field below is not a CLI flag.)

## JSON shapes

Ask for JSON. Never parse console prose; it is for humans and will
change. Event streams are JSON lines, one object per line, with the
`language` field always set.

- Event line:
  `{"type":"event","event":"FUNCTION_CALL","category":"CALL",
  "trigger":"before","language":"javascript","hash":11,"indent":1,"name":"factorial",
  "arguments":[3],"external":false}`
  followed by a result line `{"type":"result","value":6}` or an
  error line `{"type":"error","name":...,"message":...}`.
- `--scan` result:
  `{vectors, findings, scores, summary}`. `vectors` carries
  `features {calls, depth, repeat, imbalance, mix, coverage,
  events}`, `vector[6]`, `names[6]`. `findings` is a list of
  `{code, severity, message, evidence, neuron}`. `summary` carries
  `{events, findings, warnings, language, infos,
  neuron {label, score}, maxCallDepth, distinctRegions,
  findingsTruncated}`. The summary also carries an
  `unclosedFrames` count (generator tolerance, added to this
  line by the December 2026 backport).
- `--translate` result (one line):
  `{type:"translation", from, to, code, report}`. `report` carries
  `{ok, from, to, staticOnly, clean, assumptions, unsupported,
  notes, verify}`.
- Translate `verify` block:
  `{attempted, ran, interpreter, exit}` plus `stderr` when
  `ran` is false (the interpreter's output, verbatim) or `reason`
  when `attempted` is false. `ran: null` means not attempted —
  never read it as success. Only the Python leg is executed
  (under `python3`, 10 s cap); other legs record
  `attempted: false` with a reason.
- `--live` lines: `live-finding` (with `firedAt`) as findings trip,
  then `live-summary` (batch-equal findings, scores, vectors).
- `--direct` lines: `directive` as the guard acts, then
  `direct-summary` (findings, directive audit log, analysis).
- `--synthesize` lines: `synth-run` per input tried, then
  `synth-summary` (coverage, every uncovered branch with its reason).

## Reachable categories (coverage denominators)

Coverage is fired / reachable per tracer. Use `reachable` when
present. Missing `reachable` is not 30 and not zero. If you cannot
find it, report the score as unnormalised. An unknown language
falls back to all 30 (the JavaScript default) — that fallback is
why a missing field must never be read as `total`.

| Language | Reachable | Categories |
|---|---|---|
| javascript | 30 | all categories (the full engine) |
| python | 6 | ASSIGN, CATCH, CALL, FUNCTION, IF, LOOP |
| cpp | 2 | CALL, FUNCTION |
| irohscript | 5 | ASSIGN, CALL, FUNCTION, IF, LOOP (LOOP since Amendment A1) |
| basic | 5 | ASSIGN, CALL, FUNCTION, IF, LOOP |

## Findings cap

- Findings are capped at 200. `summary.findingsTruncated` is the
  dropped count. If `findingsTruncated > 0`, the finding list is a
  prefix, not the whole set — say so when you report it. Any score
  derived from the list is a score over a prefix.

## Memory model

- A finished trace releases its Stage (`Stage.release` /
  `releaseTraceRun`, added to this line by the December 2026
  backport): listeners detached, stage unregistered. Before the
  backport every Stage stayed registered forever (~137
  bytes/event retained, a 500,013-event trace leaving ~68 MB).
- The analysis summary carries an `unclosedFrames` field
  (generator tolerance, same backport).
- Full model: `docs/memory.md` in this repo, `txt/memory.md` in
  the AI bundle.

## Contract (six lines)

1. Ask for JSON. Never parse console prose; it is for humans and
   will change.
2. `--scan` returns `{vectors, findings, scores, summary}`.
   Findings are capped at 200; when `summary.findingsTruncated`
   > 0 your list is a prefix, say so when you report.
3. Every coverage number carries its own denominator. The
   full category model is 30; per-language reachable sets
   (December 2026 backport) give each tracer its own denominator
   (cpp 2, python 6, irohscript 5, basic 5). A C++ trace at 2 of
   30 against the full model — 2 of 2 against its reachable set —
   is complete for its tracer, not 28 short.
4. Event streams are JSON lines, one object per event, `language`
   field always set.
5. Translate results may carry `verify`. `ran: null` means not
   attempted, not success.
6. Nothing in the report is a measurement of your program's
   correctness. It is a measurement of what ran. Say which one
   you have when you quote it.
