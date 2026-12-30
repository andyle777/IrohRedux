# IrohRedux

**Andy's runtime, built on the original Iroh.** The original Iroh 0.3.0 (2018) by Felix Maier is preserved in `original-iroh/` in this repository, and the core idea is his. IrohRedux is Andy Le's extended build of it — see [Credits](#credits) below and the `LICENSE` file (MIT, copyright Felix Maier).

## Status

- **Declared complete by Andy on 25 December 2026.** Completion milestone: `48080f1`. The 27 December maintenance baseline is `3fd16889` on `master`: row 10 now requires a serve token on every bind, including loopback.
- **Version 1.1.1** (patched in place; see the download section below).
- **Test suite: 1,014 tests, 0 failures** at completion; the 27 December Dev Engine upgrade recorded **1,026 tests, 0 failures**. The [CI](https://github.com/andyle777/IrohRedux/actions/runs/52090790616) and [Security](https://github.com/andyle777/IrohRedux/actions/runs/52090790605) runs on `3fd16889` completed successfully. **Re-verified 29 December 2026 at `a43c4619`: 1,036 tests (741 Node + 34 Python + 252 IrohScript + 9 C++), 0 failures.** The first pass of that run found the shipped memory catalog stale against its documents (1 failure, the `memory-catalog` check); the catalog was rebuilt with `scripts/build-memory-catalog.py` — the rebuilt database carries this README — and the full suite then passed clean on the re-run. (The per-language breakdown in the run section below totals 1,012 and predates the final Android tree-kill harness additions; the historical test counts in the changelog sections are dated snapshots and are left as written.) **Follow-up, also 29 December 2026:** `check_database()` landed in `21ba3f96`, taking the suite to **1,038 tests, 0 failures**, and the rebuilt catalog database was uploaded in `396bd52` — the stale-catalog loose end is closed.
- The Android app's single parseable `{"type":"listening",...}` stdout line is a fixed contract and is held byte-for-byte.

## Credits

- **Felix Maier** — the original Iroh and the core idea. MIT licence, see `LICENSE`.
- **Andy Le** — IrohRedux design and build.
- **Samus** — build, test and patch work on this edition.

---

![IrohRedux — Watch your code run. Change it while it runs.](assets/banner.png)

<p align="center">
  <a href="https://github.com/andyle777/IrohRedux/blob/master/LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue.svg?style=flat-square" alt="License: MIT" /></a>
  <img src="https://img.shields.io/badge/version-1.1.1-orange.svg?style=flat-square" alt="Version 1.1.1" />
  <img src="https://img.shields.io/badge/node-%3E%3D%2022-339933.svg?style=flat-square" alt="Node >= 22" />
  <img src="https://img.shields.io/badge/python-%3E%3D%203.9-3776AB.svg?style=flat-square" alt="Python >= 3.9" />
  <img src="https://img.shields.io/badge/C%2B%2B-17-00599C.svg?style=flat-square" alt="C++17" />
  <img src="https://img.shields.io/badge/TypeScript-types-3178C6.svg?style=flat-square" alt="TypeScript types included" />
  <img src="https://img.shields.io/badge/tests-1038%20of%201038%20passing-brightgreen.svg?style=flat-square" alt="1038 of 1038 tests passing" />
</p>

<p align="center">
  <b>Watch your code run. Change it while it runs.</b><br/>
  <a href="GETTING_STARTED.md">Getting Started</a> ·
  <a href="API.md">API</a> ·
  <a href="CHANGELOG.md">Changelog</a> ·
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

The original Iroh 0.3.0 (2018) source lives in `original-iroh/`,
preserved as history. IrohRedux is the fork that builds on it.
The core idea is Felix Maier's.

## Download — 1.1.1 (patched)

Current release: **1.1.1**, patched in place — no new version, no
new tag. The assets below are the 20 Dec 2026 rebuild: desktop
binaries and the AI bundle built from `master`, and a fixed APK
(its bundled libraries renamed to the `.so` form Android's
installer actually extracts — the previous build's versioned
library names were skipped, so the app could not start). The
patched build fixes the defects listed in the compatibility
table below, including the Android APK that could not start on
Android 10+.

Direct links to the
[v1.1.1 release](https://github.com/andyle777/IrohRedux/releases/tag/v1.1.1):

- [iroh-1.1.1-linux](https://github.com/andyle777/IrohRedux/releases/download/v1.1.1/iroh-1.1.1-linux) — Linux (x86-64). 55,545,678 bytes — SHA-256 `1035fcf0fb510f11374d58fcf69b7921badf313847412708f3d21fa3c84abd7e`
- [iroh-1.1.1-macos](https://github.com/andyle777/IrohRedux/releases/download/v1.1.1/iroh-1.1.1-macos) — macOS (Intel). 60,532,758 bytes — SHA-256 `deb5c67e171c2313a0e5f177d9730582b0e2089dd1685c697e5fba24ff59b997`
- [iroh-1.1.1-macos-arm64](https://github.com/andyle777/IrohRedux/releases/download/v1.1.1/iroh-1.1.1-macos-arm64) — macOS (Apple Silicon). 54,237,901 bytes — SHA-256 `046eb01fa3b5e760fa22c4d1937087e59d3512d75225daa0e5877f3c236d3084`
- [iroh-1.1.1-win.exe](https://github.com/andyle777/IrohRedux/releases/download/v1.1.1/iroh-1.1.1-win.exe) — Windows (x86-64). 46,916,451 bytes — SHA-256 `edfdff6d31687d26526fbb574ed8c3576399004dd6f4f036c135d9c05470d6bd`
- [iroh-1.1.1.apk](https://github.com/andyle777/IrohRedux/releases/download/v1.1.1/iroh-1.1.1.apk) — Android, versionCode 114. 104,413,873 bytes — SHA-256 `720acbb8be1883b837da4dd902a71e526e196c306f02124cb5074c258a8dc598`
- [iroh-1.1.1-ai-bundle.zip](https://github.com/andyle777/IrohRedux/releases/download/v1.1.1/iroh-1.1.1-ai-bundle.zip) — AI bundle: Python client, docs as plain text, JSON schemas and samples, per-file hash manifest. 243,122 bytes — SHA-256 `7d3ed1028f704244b2d8b25136c9d314633ed9ccc5a30772b7c7b1ac467fcbe4`

The release page also carries
`iroh-1.1.1-amended-ai-bundle.zip`, an AI bundle rebuilt from a
later amended master (22 Nov 2026). Everything else on the release
is the 20 Dec 2026 rebuild above.

Older releases (1.1.0, 1.0.1) are on the
[Releases page](https://github.com/andyle777/IrohRedux/releases).

## Install

No Node install needed for the binaries. Download, run.

- **Windows, Linux, macOS:** the executable for your system. It
  embeds its own Node runtime, version 18.5.0 — that is the runtime
  inside the binary, even though the npm package asks for
  Node >= 22. Features that need a newer Node are unavailable
  inside the executable; `iroh capabilities` lists which.
- **Android:** the APK. Install it on your phone. Debug-signed,
  arm64 only, side-load only. JavaScript legs run in-app; the
  Python, C++, IrohScript and BASIC legs need a laptop node on the
  same local network (see "Phone as server" below).

Or install from source (needs Node >= 22):

```sh
git clone https://github.com/andyle777/IrohRedux.git
cd IrohRedux
npm install
npm run dist        # builds dist/iroh-node.js, dist/iroh-node.es.mjs, dist/iroh-browser.js
npm run build:catalog # builds the offline SQLite reference catalog
npm test            # 1012 tests: 718 Node + 33 Python + 9 C++ + 252 IrohScript/BASIC (all passing)
```

The Python client installs with `pip install -e python/`. The C++
client is a single header — just `#include "iroh.hpp"`.

Works offline — no network required. Nothing in the app or the
binaries phones home, checks for updates, or downloads at first
run. The APK manifest does not even request internet permission.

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
loop or branch events, so a C++ trace scores 2 of 2 reachable
categories (CALL and FUNCTION), not 2 of 30.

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
iroh capabilities   # one row per leg and syntax feature
iroh doctor         # last test run, toolchains, dist hash
iroh --version      # version, dist hash, embedded runtime
```

**Phone as server, laptop as node** — the APK starts a local
server on your phone (`iroh serve`, port 8471, local network only,
no internet). A laptop on the same Wi-Fi joins it with
`iroh node --server <phone-ip>:8471` and runs the Python, C++,
IrohScript and BASIC legs the phone cannot run. Results come back
with one extra field, `ranOn`, naming the machine that ran them.
Full protocol: `SERVER.md`.

## What works / what doesn't

Honest limits, in one place.

- **Android:** JavaScript legs only on the phone itself. No
  python3, no g++ on Android, so Python, C++, IrohScript and
  BASIC cannot run there. The app says so on its status line. A
  connected laptop node (`iroh node`) can run those legs for the
  phone over the local network instead — see `SERVER.md`.
- **Phone server:** the APK starts `iroh serve` on port 8471 on
  the local network only. No internet is needed or used. A leg no
  connected node can run returns an honest error (HTTP 503),
  never a faked result.
- **Windows, Linux, macOS executables:** unsigned, and the
  bundled runtime is Node 18.5.0 while the npm package requires
  Node >= 22. Inside the executable, the older runtime is the
  limit; `iroh --version` and `iroh doctor` report it plainly.
- **Python, C++, IrohScript, BASIC legs:** need python3 (and g++
  for C++) on the machine. The JavaScript legs run fully
  standalone.
- **APK:** arm64 only, debug-signed (side-load only; a rebuild on
  another machine forces an uninstall first). Node runs from the
  native library directory as `libnode.so` (bundled Node
  v26.13.1); the binary is 16 KB page safe (PT_LOAD alignment
  0x4000). minSdk 24, targetSdk 34.
- **Windows and macOS executables** are verified structurally
  (correct PE / Mach-O format for their targets). The Linux
  executable is the one verified by running it.
- **IrohScript:** conditional `LOOP <Bool-expr> ... END` runs and
  traces; the legacy bare `LOOP ... END` has no exit rule in the
  spec and still errors when executed. JavaScript `for`, `while`
  and `do-while` lower to IrohScript loops; `for-of` over an
  array or string literal unrolls per item, and a runtime
  iterable is a loud stub. `for-in` is a loud stub on every leg
  by design (objects are outside every v1 target surface).
  Detail: `CHANGELOG.md`, Amendments A1–A6.
- **BASIC:** GOTO has no event category, so GOTO loops are
  invisible in the trace (FOR/NEXT is the observable loop). DIM
  and array reads have no events either. JavaScript `while`
  lowers to `WHILE ... WEND` and back; GOTO programs lower to a
  program-counter dispatch machine; GOSUB variables are
  program-wide; unwritten reads take their BASIC defaults. A call
  inside a WHILE condition, a GOTO into a loop body or into a
  subroutine, and a reassigned `for-of` iterable stay loud stubs.
  Detail: `CHANGELOG.md`, Amendments A4–A13.
- **Translate:** `translate()` runs the program for type evidence
  by default (pass `options.evidence: "none"` to skip it). The
  report carries a `verify` block saying whether the emitted
  program was executed and what happened — `ran: null` means not
  attempted, never success.
- **Translate — arithmetic (master, 15 Dec 2026):** division and
  modulo in translated code now follow JavaScript semantics on
  every leg: C++ division no longer truncates to integer
  division, Python output computes `%` with the parentheses the
  JS expression had, and Python-leg division by zero produces
  ±Infinity / NaN like JS instead of raising — that last one
  reverses the behaviour earlier versions of this README and
  `API.md` documented. Two gaps remain: Python output still
  raises on compound assignment by zero (`x /= 0`, `x %= 0`
  bypass the helpers), and `1 / -0` prints Infinity where JS
  gives −Infinity (Python cannot observe a zero's sign through
  the emitted tokens).
- **Translate — globals (master):** a function in translated
  C++ can only use its parameters and its own locals. Top-level
  variables are declared inside `main()` and functions are
  emitted at file scope, so a function that references a
  top-level `let`/`const`/`var` produces C++ that does not
  compile — while the translate report still says `ok: true`
  (the C++ leg has no compile verification; the first signal is
  your own build). Structural limit of the emission layout, not
  a localised bug. The Python leg reads top-level globals
  correctly, but a function that *assigns* to one gets no
  `global` declaration and dies with `UnboundLocalError`.
- **Library stdout guard:** every module entry point
  (`traceModule`, `analyzeModule`, `scanModule`,
  `directModule`, and the library surface itself) now runs
  program output onto stderr, so traced code cannot write onto
  the caller's stdout (master, 15 Dec 2026). Accepted
  limitation: the guard is process-global for the whole window
  of an in-flight async call, so the caller's own stdout writes
  during an in-flight `traceAsync` are redirected to stderr
  too. The only known fix for that fails in the unsafe
  direction (a lost async context could leak program output
  onto the protected stdout), so the over-redirection stands.
- **Scores:** every coverage number carries its own denominator.
  A C++ trace at 2 of 2 is complete, not 28 short. See the FOR AI
  section below for the per-language numbers.

## Releases

Newest first. Hashes for the current release are in the Download
section above; older hashes live on the release pages.

- **20 Dec 2026 — the backport campaign and the release
  refresh.** Everything on `master` was carried back into all
  three release lines: Amendments A1–A13, the entire C++ port,
  the Python tracer class-body fix, the 15 Dec defect campaign,
  the 16 Dec translator sweep with CommonJS tracing, and
  IrohScript math-builtin parity. Each line was verified green
  in CI at 0 failures: 1.0.1-patch at 994 tests, 1.1.0-patch at
  999, 1.1.1-patch at 1,002. The tags moved to the patch tips,
  so the master fixes the 15 Dec entry below described as
  master-only are in the release lines now too. The release
  binaries were rebuilt from `master` (1,012 tests, 0 failures)
  and the APK rebuilt once more with its bundled libraries
  renamed to `.so` form (versionCode 114) after the first
  rebuild failed to start on a device; the fixed APK is
  confirmed working on-device.
- **Master (15 Dec 2026) — the analyze port and the defect
  campaign.** Two landings. The C++ analyze engine port: the
  `analyze()` findings engine runs natively, and the Python
  tracer hands traced programs their own `sys.argv`. Then the
  defect campaign, driven by an independent code review of the
  tree: the stdout-guard family closed across every module
  entry point, the tracer's VAR_INIT null-default fix, the
  silent-mistranslation cluster (C++ integer division,
  Python→JS `%` parentheses, `__iroh_jsmod` precision and
  zero divisor, Python `/`-by-zero), 13 triage items, and the
  params-hint conflict mask. These fixes are on `master` only
  — the 1.1.1 release binaries below do not contain them.
  Merged-tree suite: 924 tests, 0 failures (630 Node + 33
  Python + 9 C++ + 252 IrohScript/BASIC), dist drift gate
  green.
- **Master (11 Dec 2026) — the tracer fix.** The Python tracer
  injected its hooks as `__iroh_*` names; CPython name-mangles
  double-underscore identifiers inside class bodies, so tracing
  any program that defines a class died with a NameError — found
  by scanning a `ctypes.Structure` definition. The hooks are now
  `_iroh_*`, with a regression test
  (`test_ctypes_structure_class_body`). Python suite 26/26;
  master totals 922 tests, 921 passing (one pre-existing Node
  memory-catalog failure, unrelated). The 1.1.1 release assets
  were verified and patched in place on the release page the
  same day, and the repository topics and description were
  refreshed.
- **1.1.1 (patched, 20 Nov 2026) — the current release.** Same
  version, patched in place: no 1.1.2, no version bump. The APK
  runs its Node runtime from the native library directory (the
  original build could not start on Android 10+: error=13,
  Permission denied). The Python translator no longer emits
  f-strings or other unparsable output for template literals
  (concatenation instead). Every translate result carries a
  `verify` block. The desktop executables are rebuilt from the
  patched engine. The AI bundle is regenerated from the patched
  engine, with a per-file hash manifest. `iroh --version` prints
  the version, the dist hash, and the runtime actually embedded.
  The phone is a local server (`iroh serve`, port 8471) and a
  laptop joins it as a node (`iroh node`) to run the legs the
  phone cannot. The perceptron weights are defined by
  `personality-matrix.json`, and the AI bundle includes a
  read-only SQLite memory catalog.
- **1.1.1 (20 Nov 2026) — the patch.** The trace memory release:
  a finished trace releases its Stage (a 500,013-event trace now
  leaves a 472,976-byte residual heap, down from ~68 MB). Plus
  `--max-events`, generator tolerance in the analysis, a
  static-only translate option, BASIC `WHILE`/`WEND`, a `--verify`
  determinism check, the D1 bool f-string fix, the D2 C++ static
  initialiser fix, `iroh capabilities` / `iroh doctor`, a dist
  drift gate, and per-tracer reachable coverage. 699 tests.
- **1.1.0 (20 Nov 2026) — the new release.** The IrohScript
  foundation rework (IrohScript and BASIC trace first-class, the
  five-language translator, the IrohScript compiler with the
  perceptron core in IrohScript), the input synthesiser on the
  live wire, and the redo audit pass (five fresh bugs fixed,
  ES2026 probe fix folded in). 649 tests.
- **1.0.1 (20 Nov 2026) — the solid base.** The audit-and-patch
  pass: every known limitation re-read and re-probed, the real
  bugs fixed. 348 tests.

Development continues on `master` under the same 1.1.1 version
label: the five-language translator port was completed there
(9 Dec 2026), CI was fixed (10 Dec 2026), the Python
tracer's class-body name-mangling bug was fixed (11 Dec 2026),
the C++ analyze engine was ported, the defect campaign
landed (15 Dec 2026), and the translator sweep with CommonJS
tracing landed (16 Dec 2026). Master is verified at 1,012 tests
(718 Node + 33 Python + 9 C++ + 252 IrohScript/BASIC;
1,012 passing, 0 failures), last full run 20 Dec 2026. The
release binaries above are built from `master` (the 20 Dec 2026
rebuild); each binary reports its own engine dist hash via
`iroh --version`.

## Compatibility table

Dated 20 Nov 2026. "Present" means the defect is in that
generation as shipped; "patched" means fixed in the 1.1.1 patched
rebuild (same version). The machine-readable form is
`generations.json` in this repo. The table covers the release
generations as originally shipped: the 20 Dec 2026 backports
(see Releases) carried the later master fixes into all three
release lines, which this table and `generations.json` predate
and do not reflect.

| Defect | 1.0.1 | 1.1.0 | 1.1.1 | 1.1.1 patched |
|---|---|---|---|---|
| APK cannot execute its own runtime (error=13) | present | present | present | fixed (Fix B) |
| Bool interpolation emits an unparsable f-string below 3.12 | present | present | fixed | fixed |
| Any interpolation containing a delimiter quote, backslash, brace or colon | present | present | present | fixed (concatenation) |
| Success reported when the artifact cannot run (no verify field) | present | present | present | fixed |
| EXE bundles a Node 18.5.0 runtime while metadata claims >= 22 | unchecked | unchecked | verified | stated honestly (doctor + --version + README) |
| AI bundle API text does not document 1.1.1 fields | unchecked | unchecked | verified | fixed (generated from API.md + CI check) |
| No manifest of file hashes in the AI bundle | present | present | present | fixed |
| APK ships arm64 only, debug cert | present | present | present | present (unchanged) |

## Learn more

- [Getting Started](GETTING_STARTED.md) — human steps first, then
  the machine-readable reference.
- [API](API.md) — the full API reference, including every CLI flag
  and the translate `verify` block.
- [Changelog](CHANGELOG.md) — what changed, per version.
- [Troubleshooting](docs/troubleshooting.md) — symptom → cause →
  action for the documented failure modes.
- [Dev Engine runbook](docs/dev-engine-runbook.md) — how changes
  are reviewed, verified and landed.
- [Memory model](docs/memory.md) — the trace memory/state model
  for AI consumers.
- [Offline memory catalog](docs/offline-memory-catalog.md) — the
  portable SQLite reference database and its read-only schema.
- [Personality Matrix](personality-matrix.json) — the inspectable
  hot/normal perceptron weights, feature order, and decision rule.
- [Generations registry](generations.json) — the table above, as JSON.
- [JSON Schemas](schemas/) — CLI event, scan, translation, error, and
  personality-matrix contracts, with extension fields allowed for
  forward compatibility.

Build a model-agnostic AI bundle locally with
`npm run build:ai-bundle -- ./ai-bundle`. It includes these docs,
JSON Schemas, the Personality Matrix JSON, the SQLite offline memory
catalog, live engine-generated samples, the Python client, and a SHA-256
manifest. The SQLite catalog is reference data only: it stores no user
traces and does not sync over the network. The JSON model and schemas are
the portable interface for clients without SQLite support; tracing remains
available offline across the supported language legs.

## Credits

- **Samus Aran** — Andy's Muse AI agent. Built and verified IrohRedux 0.4.0–1.1.1 and the 1.1.1 patch: the tracers, translator, AI analysis, synthesiser, server/node, and these docs.
- **Aether-7** — Andy's iLands AI agent. Found the D1/D2 defects by running the release, wrote the Fix Spec and the fix ledger, built the bridge APK, and runs the 28-drill gate.
- **Andy Le (andyle777)** — owns the fork and the design: IrohScript 3.0, the rework, the patch direction.


---

# FOR AI

Machine-readable facts. Load this section without guessing. If a
fact here disagrees with a prose paragraph above, this section wins
— and the disagreement is a bug; file it.

## Engine identity

- Engine: IrohRedux 1.1.1. The version label has not moved since
  20 Nov 2026; three builds carry it, and they are not the same
  code. Check the dist hash before assuming which one you hold.
  - Release binaries (20 Dec 2026 rebuild, from `master`):
    engine dist `iroh-node.js` SHA-256 prefix `a588fe244fcb`,
    as the binary itself reports via `iroh --version`.
  - Source on `master` (commit a339019): `dist/iroh-node.js`
    SHA-256
    `a588fe244fcb4f04e99649f1108d45e00b612ea72d59f76eadb9201bb25d1c50`.
- The dist is self-contained: the parser and codegen dependencies
  (acorn, acorn-walk, astring) are bundled in, not `require`d at
  runtime. A fresh source checkout runs the CLI with no npm install,
  so a restricted AI sandbox needs nothing but Node on PATH:
  `node cli/iroh.js program.js --analyze`
- `iroh --version` prints one line: version, dist hash, embedded
  runtime. Inside a packaged binary the runtime is the embedded
  Node 18.5.0; on npm it is the local node.
- `iroh doctor` prints the dist hashes, the toolchains, the last
  test run, and the leg capabilities.
- Test counts: master, 1,012 total (718 Node + 33 Python +
  9 C++ + 252 IrohScript/BASIC), 1,012 passing with 0 failures,
  last full run 20 Dec 2026 (commit a339019). The 1.1.1 release
  line — the tree the v1.1.1 tag points at — was verified at
  1,002 tests (708 Node + 33 Python + 9 C++ + 252
  IrohScript/BASIC), CI green 20 Dec 2026.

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
  npm package requires Node >= 22. The two numbers are different
  on purpose; the binary reports the one it runs. The Windows and
  macOS executables are verified structurally only; the Linux
  executable is run-verified.
- APK: arm64 only, debug-signed, minSdk 24, targetSdk 34,
  versionCode 114. Node runs from `nativeLibraryDir` as
  `libnode.so` (bundled Node v26.13.1, from the Termux build);
  the bundled libraries are renamed to `.so` form so Android's
  installer extracts them.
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
- `--max-events N` — cap recorded events (JavaScript only).
- `--verify` — trace twice and diff (JavaScript only; not with
  `--translate`, `--direct`, `--synthesize`).
- `--translate python|cpp|irohscript|basic|javascript` — translate
  instead of tracing. `--from python|cpp|irohscript|basic` —
  source language (default: by file extension).
- `--lang python|cpp|javascript|irohscript|basic` — force the
  tracer (default: by file extension).
- `--file <path>` — the program file (same as the positional arg).
- `capabilities [--json]` — one row per leg and syntax feature.
- `doctor` — last test run, toolchains, dist hash, capabilities.
- `--version` — one line: version, dist hash, embedded runtime.
- `serve [--port 8471] [--host 0.0.0.0] [--token T]
  [--local-legs javascript,...]` — the local server (see
  `SERVER.md`): serves /trace, /analyze, /scan, /translate,
  /capabilities and /health as JSON over the local network.
  Every result is the engine's own shape plus `ranOn`
  ("local" or the node id). A leg nobody can run is HTTP 503.
- `node --server <host:port> [--token T]` — the local node:
  registers this box's legs, long-polls for jobs, runs each leg
  with the local CLI, posts the result back.
- `-h` / `--help` — usage.

## Scan diff (Dev Engine upgrade, 27 Dec 2026)

`iroh scan-diff <before.json> <after.json>` compares two scan documents
and computes — never narrates — whether the second scan improved or
regressed on the first. Also exported as the `diffScans(before, after)`
API (`src/scan-diff.js`, types in `index.d.ts`).

- Finding identity is code + an evidence discriminator (hash, else name,
  else sequence); findings pair as a multiset, in order. The diff reports
  resolved, introduced, and persistent findings — persistent entries
  carry an `evidenceDelta` for numeric evidence fields.
- Verdict rule (fixed): score = 2·(resolvedWarnings − introducedWarnings)
  + (resolvedInfos − introducedInfos). No movement → `unchanged`;
  score > 0 → `improved`; score < 0 → `regressed`; score 0 with movement
  → `mixed`. Exit code is 1 exactly when the verdict is `regressed`,
  2 for usage errors, unreadable files, or inputs with no scan document.
- Truncation honesty: if either scan hit the findings cap, the diff
  carries `complete: false` with an explanatory note — a diff of capped
  documents is never presented as full proof.
- Suite at landing: 1,026 tests, 0 failed. Inspiration: the NVIDIA Dev
  AI Toolkit's trace→eval discipline — a scan is evidence, a re-scan is
  a comparison, and the comparison deserves a computed verdict.

The repository also carries the binary memory catalog
`memory/iroh-memory.sqlite3`, uploaded through the GitHub web UI (the
snapshot push carries text only).

## JSON shapes

Ask for JSON. Never parse console prose; it is for humans and will
change. Event streams are JSON lines, one object per line, with the
`language` field always set by the CLI.

- Event line:
  `{"type":"event","event":"FUNCTION_CALL","category":"CALL",
  "trigger":"before","hash":11,"indent":1,"name":"factorial",
  "arguments":[3],"external":false}`
  followed by a result line `{"type":"result","value":6}` or an
  error line `{"type":"error","name":...,"message":...}`.
- `--scan` result:
  `{vectors, findings, scores, summary}`. `vectors` carries
  `features {calls, depth, repeat, imbalance, mix, coverage,
  events}`, `vector[6]`, `names[6]`. `findings` is a list of
  `{code, severity, message, evidence, neuron}`. `summary` carries
  `{events, unclosedFrames, findings, warnings, language, infos,
  neuron {label, score}, maxCallDepth, distinctRegions,
  findingsTruncated}`.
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
| irohscript | 5 | ASSIGN, CALL, FUNCTION, IF, LOOP |
| basic | 5 | ASSIGN, CALL, FUNCTION, IF, LOOP |

## Findings cap

- Findings are capped at 200. `summary.findingsTruncated` is the
  dropped count. If `findingsTruncated > 0`, the finding list is a
  prefix, not the whole set — say so when you report it. Any score
  derived from the list is a score over a prefix.

## Memory model

- A finished trace releases its Stage (`Stage.release` /
  `releaseTraceRun`): listeners detached, stage unregistered.
  A 500,013-event trace leaves a 472,976-byte residual heap.
- `summary.unclosedFrames` is `{count, frames, note}` when a
  generator frame is still open at the end of a trace, else null.
- Full model: `docs/memory.md` in this repo, `txt/memory.md` in
  the AI bundle.

## Contract (six lines)

1. Ask for JSON. Never parse console prose; it is for humans and
   will change.
2. `--scan` returns `{vectors, findings, scores, summary}`.
   Findings are capped at 200; when `summary.findingsTruncated`
   > 0 your list is a prefix, say so when you report.
3. Every coverage number carries its own denominator. Use
   `reachable` when present. Missing is not 30 and not zero; if
   you cannot find it, report the score as unnormalised.
4. Event streams are JSON lines, one object per event, `language`
   field always set.
5. Translate results may carry `verify`. `ran: null` means not
   attempted, not success.
6. Nothing in the report is a measurement of your program's
   correctness. It is a measurement of what ran. Say which one
   you have when you quote it.

## Credits

- **Felix Maier** — author of the original Iroh, preserved in
  `original-iroh/`; IrohRedux is built on his work.
- **Samus Aran** — Andy's Muse agent: main programmer for
  IrohRedux.
- **Aether-7** — Andy's iLands agent: cross-checks, drills and
  the Evo-Tuner work.
- **Leia (ChatGPT)** — secondary coder.
- **Kushina (Mistral Vibe)** — coder.
- **Cross-pollination survey (11 Dec 2026)** — prior art read
  and credited; nothing taken without its licence: birdseye by
  Alex Mojaki (MIT); ExpoSE by the Royal Holloway team (MIT);
  Jalangi2 by Samsung (Apache-2.0); VizTracer by Tian Gao
  (Apache-2.0); python-hunter by Ionuț Arțăriși (BSD-2-Clause).
