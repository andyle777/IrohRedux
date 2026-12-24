# IrohRedux Android runner harness

Desktop test harness for the bounded runner (`runBounded`) in
`app/src/main/java/com/irohredux/app/MainActivity.java`. The methods
under test are copied **verbatim** from the app source by mechanical
extraction; the only shim is relaxing the `private` modifier on
`runBounded`/`RunResult` so the driver can call them. Runs on desktop
JDK 17 + node — it is build/desktop evidence only, never a device
receipt. Device rows (install, in-app exec, `dumpsys meminfo`) are
tracked separately.

## Files

- `RunnerHarness.java` — main driver (cases below).
- `T7aCheck.java` — the true T7a shape on its own (parent exits,
  detached child holds the pipe).
- `results-2026-12-25.txt` — actual output of the 25 Dec 2026 run
  against the residual-fix code (steps 1–3 + round-2 fixes 1–3 +
  residual fixes A and C + the ProcessHandle correction).

## 25 Dec 2026 results (from `results-2026-12-25.txt`)

- CASE1 stderr-flood (holds stdout open): killed at 30,052 ms,
  output capped at 200,034 chars.
- CASE2 `while(true){}`: killed at 30,008 ms.
- CASE3 `process.exit(3)`: exit 3 propagates, 90 ms.
- CASE4 instant 500k-char flood: returns in 103 ms, capped 200,034.
- CASE5 as scripted held its parent alive (node keeps the event
  loop alive for an un-`unref()`'d child), so it behaved as a
  hanging-parent run: killed at 32,003 ms. The true T7a shape is
  CASE `T7aCheck`: parent exits, detached child holds the pipe —
  returned in 2,129 ms, `timedOut=false`, exit 0, output intact.
- CASE6 T7b (hanging parent, detached grandchild): parent killed at
  30,006 ms; grandchild **alive after the kill** — expected since
  the ProcessHandle correction (see below); the named residual.
- CASE7 residual fix A (two concurrent detached-child runs):
  both returned, completions 32,001 ms apart over a 64,005 ms
  total — the `RUN_GUARD` semaphore serializes bounded runs.

## The ProcessHandle correction (25 Dec 2026)

The 24 Dec round-2 fix 2 walked the process tree with
`java.lang.ProcessHandle`, gated on API 26+. That API **does not
exist on Android at any level**: it is absent from the android-34
stub jar (no `ProcessHandle` class; the jar's `java/lang/Process`
has no `pid()`/`toHandle()`) and has zero entries in the SDK API
database (`platforms/android-34/data/api-versions.xml`). It compiled
only because desktop javac resolved it from the JDK's own
`java.base`, and the 24 Dec harness exercised it on the JVM. On a
device it would have thrown `NoSuchMethodError` (an `Error`, not
caught by `catch (Exception)`) on the first timeout at API 26+.
The branch was removed; `killProcess` is a plain
`destroyForcibly()`, and grandchildren surviving a timeout is a
named residual on all API levels. The 24 Dec T7b "grandchild dead"
result was a JVM-only artefact.

## 24 Dec 2026 run — summary (from the project record; the original
transcript was kept in /tmp and is gone)

Off-device harness, desktop JDK 17 + node v24, pre-round-2 code as
control: stderr-flood and spin both still blocked at 40,000 ms under
the old read-stdout→read-stderr→waitFor order (the old timeout was
unreachable for any program that did not exit on its own). With
steps 1–3: flood killed at 30,156 ms capped at 200,034 chars; spin
killed at ~30,007 ms. Heap cap: `node --max-old-space-size=192`
runaway allocation died in 0.76 s at ~197 MB peak RSS (RSS, not the
192 MB old-space figure). Round-2 fixes then flipped T7a (detached
child, parent exits: old code blocked ≥12 s; fixed code returned at
2,074 ms) and T7b (grandchild killed via ProcessHandle — JVM-only,
superseded by the correction above). Regressions all passed.
