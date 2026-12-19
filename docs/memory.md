# Trace memory / state model

For AI consumers loading IrohRedux traces. Short and factual; every
claim comes from the code in this tree (`src/index.js`, `src/setup.js`,
`src/analyze.js`, `src/scan.js`, `src/translate.js`).

## What a trace holds while it runs

A trace runs inside a `Stage` (`Iroh.Stage`). The Stage registers
itself in `Iroh.stages` under a unique key (`src/index.js`: the
constructor does `iroh.stages[stage.key] = stage`) and holds its
listeners (one list per event category). The generated (patched)
script reads the Stage through the registry while it evaluates.

## Release: a finished trace releases its Stage (backported)

As shipped in Nov 2026, 1.0.1 had no `Stage.release` and no
`releaseTraceRun`: a finished Stage stayed registered in
`Iroh.stages` forever, and its listeners (and their closures) kept
the whole trace alive. The Dec 2026 backport brought the release
step to this line: `trace()`, `traceAsync()` and `direct()` now
release their Stage when the run ends (`Stage.prototype.release`,
`releaseTraceRun`), and `--max-events` caps a runaway trace.

Measured on this box before the backport (Node 24.22.1,
`--expose-gc`): 200 traces of the 150-loop program (763 events
each, 152,600 events total) left a ~44,000 KiB residual heap after
dropping the caller's references and two GC passes — roughly 288
bytes per event retained, because each Stage held its listeners,
closures, and patched script as well as its events. That growth is
what the release step removes; the suite's memory tests measure a
dropped 100k-event trace leaving almost no heap behind.

## Coverage denominators

Coverage denominators are per-tracer reachable sets (backported
from the 1.1.1 line's F4). `scores.coverage` carries `{fired,
reachable, total, value}`: `reachable` is the number of categories
that tracer can fire at all (30 for JavaScript), `total` is the
JavaScript model's 30, and `value` = fired/reachable.
`missingCategories` lists the reachable categories that did not
fire. As shipped in Nov 2026 this line reported fired/30 for every
language; the backport replaced that with the reachable sets below.

| Language | Reachable | What the tracer can see |
|---|---|---|
| javascript | 30 | all categories (the full engine) |
| python | 6 | ASSIGN, CATCH, CALL, FUNCTION, IF, LOOP |
| cpp | 2 | CALL, FUNCTION (function-level only) |
| irohscript / basic | 5 | ASSIGN, CALL, FUNCTION, IF, LOOP |

A C++ trace at 2 of 2 reachable is complete at function level,
not 28 short. Source of truth: `src/labels.js` (the reachable
sets) and `src/analyze.js` (the scorecard).

## findingsTruncated

Findings are capped at 200 (`maxFindings`, default 200).
`summary.findingsTruncated` is the dropped count. If it is > 0,
the finding list is a prefix, not the whole set — say so when you
report it. Any score derived from the list is a score over a
prefix. The dropped findings are counted, never hidden.

## Translate verification

This patched 1.0.1 tree adds `report.verify`:
`{attempted, ran, interpreter, exit}`, with `stderr` when execution
fails or `reason` when it is not attempted. Only Python output is
executed, under `python3` with a 10-second limit. `ran: null` means
not attempted; `report.ok` alone is not proof that generated code ran.

Template literals translated to Python use concatenation rather than
f-strings, so quoted or boolean interpolation no longer creates the
known Python 3.9–3.11 parse error. The verification block still reports
the actual execution outcome and interpreter.

## What this file does not cover

This is the trace memory/state model only. Engine identity, CLI
flags, and JSON shapes live in `README.md` (FOR AI) and `API.md`
(FOR AI). The generations registry is `generations.json`.
